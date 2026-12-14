/*  YabaSanshiro -- Vulkan renderer: segmented GPU timings.

    This file is part of YabaSanshiro.

    Off unless YAB_VK_PROF=1.  Every field writes eight GPU timestamps into a
    query pool: the two submissions the field makes (the texture/vertex upload
    and the frame) are the only things measured, so the numbers are pure GPU
    execution time and never include a fence, semaphore or present wait.

    Slots per field (RING fields in flight, read back 32 fields later):

        0 frame command buffer begin
        1 before the frame's render pass is begun
        2 after that render pass ends
        3 after the final pass and the sub-render blit
        5 frame command buffer end
        6 upload command buffer begin
        7 upload command buffer end

    Every mark sits outside a render pass: the device is created with API 1.1,
    where a timestamp inside a pass is invalid and the driver silently drops it.

    Segments printed: upload, setup, main (VDP2 layers + VDP1 + effects),
    present (final pass + blit), total.  */
#ifndef VK_GPU_PROF_H
#define VK_GPU_PROF_H

#include <vulkan/vulkan.h>
#include <stdint.h>
#include <time.h>
#include <stdlib.h>
#include "../libretro/log.h"

/* The emulated field counter, so a window can be paired with the same window of
   another run (Vulkan vs GLES, one save state, same content). */
extern "C" unsigned Vdp2FieldSeq(void);

/* The stage a timestamp is recorded at.  ALL_COMMANDS waits for every earlier
   command to finish before the counter is written, which on a tiled driver can
   serialize the bin pipeline; a narrower stage measures the same span with less
   intrusion.  YAB_VK_TS_NARROW selects the narrow one for A/B. */
#ifdef YAB_VK_TS_NARROW
#define VKGPUPROF_STAGE VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
#else
#define VKGPUPROF_STAGE VK_PIPELINE_STAGE_ALL_COMMANDS_BIT
#endif

namespace VkGpuProf {

/* TEMPORARY probe (YAB_VK_MARKCOST): eight extra slots, so a burst of marks with
   nothing between them can be timed.  The ring layout of a normal build is
   untouched. */
#ifdef YAB_VK_MARKCOST
enum { SEG_COUNT = 21, RING = 64 };
#else
enum { SEG_COUNT = 13, RING = 64 };
#endif

enum {
  SEG_FRAME_BEGIN = 0,
  SEG_SETUP_END = 1,    /* command buffer recorded, main pass not begun yet */
  SEG_MAIN_END = 2,     /* after the VDP2/VDP1 render pass */
  SEG_PRESENT_END = 3,  /* after the final pass and the sub-render blit */
  SEG_FRAME_END = 5,
  SEG_PASS_BEGIN = 4,   /* main render pass begun: splits setup from in-pass */
  SEG_UPLOAD_BEGIN = 6,
  SEG_UPLOAD_END = 7,
  /* The VDP1 sprite pass is a submission of its own, made before the frame that
     composites it, so it needs its own pair or the frame's total under-reports. */
  SEG_VDP1_BEGIN = 8,
  SEG_VDP1_END = 9,
  /* TEMPORARY probe: end of the atlas copy block of the upload command buffer,
     so the upload segment splits into "atlas layout+copy" and "the flush copies
     plus whatever else f() records". */
  SEG_COPY_END = 10,
  /* TEMPORARY probe: the second upload submission of a field.  A field makes
     two (VDP1 vertex flush, then the VDP2 one with the atlas copy); one pair of
     slots per submission, or the later marks overwrite the earlier ones. */
  SEG_UPLOAD1_BEGIN = 11,
  SEG_UPLOAD1_END = 12
#ifdef YAB_VK_MARKCOST
  , SEG_MK0 = 13, SEG_MK1 = 14, SEG_MK2 = 15, SEG_MK3 = 16,
  SEG_MK4 = 17, SEG_MK5 = 18, SEG_MK6 = 19, SEG_MK7 = 20
#endif
};

/* Vulkan 1.3's global timestamp (stage NONE) is the only one a render pass
   accepts; the headers this tree builds against stop at 1.2, so the entry point
   is looked up by name.  A device below 1.3 leaves it NULL and the in-pass
   marks are dropped by the driver (they then show up as unavailable). */
typedef void (*PFN_vkCmdWriteTimestamp2_t)(VkCommandBuffer, uint64_t, VkQueryPool, uint32_t);

struct State {
  int enabled;
  VkDevice device;
  VkQueryPool pool;
  float period;          /* nanoseconds per tick */
  PFN_vkCmdWriteTimestamp2_t ts2;
  unsigned frame;
  unsigned frames;       /* frames accumulated since the last line */
  int uploadOpen;        /* one reset pair per field, first upload wins */
  unsigned debugN;
  double acc[SEG_COUNT];
  double cpuAcc[6];
  double vdp1Acc;
  double passBeginAcc;   /* SETUP_END -> PASS_BEGIN */
  double copyAcc;
  double upload1Acc;
  unsigned upload1N;
  unsigned uploadN;     /* upload submissions of the field being recorded */
  unsigned vdp1N;
#ifdef YAB_VK_MARKCOST
  double mkAcc[8];      /* per-mark span of the burst, average over the window */
#endif
  State() : enabled(-1), device(VK_NULL_HANDLE), pool(VK_NULL_HANDLE), period(0.0f), ts2(NULL),
            frame(0), frames(0), uploadOpen(0), debugN(0), vdp1Acc(0.0), passBeginAcc(0.0), copyAcc(0.0), upload1Acc(0.0), upload1N(0), uploadN(0), vdp1N(0) {
    for (int i = 0; i < SEG_COUNT; i++) acc[i] = 0.0;
    for (int i = 0; i < 6; i++) cpuAcc[i] = 0.0;
#ifdef YAB_VK_MARKCOST
    for (int i = 0; i < 8; i++) mkAcc[i] = 0.0;
#endif
  }
};

inline State &state() { static State s; return s; }

/* Creates the query pool the first time it is asked for.  Returns false when
   the device cannot do timestamps at all or the env var is not set. */
/* Builds for a front end that cannot pass environment variables turn the probe
   on by default with -DYAB_PROBE_DEFAULT_ON=1. */
#ifndef YAB_PROBE_DEFAULT_ON
#define YAB_PROBE_DEFAULT_ON 0
#endif

inline bool init(VkDevice device, VkPhysicalDevice physical) {
  State &s = state();
  if (s.enabled >= 0) return s.enabled != 0;
  s.enabled = 0;
  const char *e = getenv("YAB_VK_PROF");
  if (e != NULL ? (e[0] != '1') : (YAB_PROBE_DEFAULT_ON == 0)) return false;
  if (device == VK_NULL_HANDLE || physical == VK_NULL_HANDLE) return false;

  VkPhysicalDeviceProperties props;
  vkGetPhysicalDeviceProperties(physical, &props);
  if (props.limits.timestampPeriod <= 0.0f) {
    LOG_INFO("gpuprof: the device reports no timestamp support");
    return false;
  }

  VkQueryPoolCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
  info.queryType = VK_QUERY_TYPE_TIMESTAMP;
  info.queryCount = SEG_COUNT * RING;
  if (vkCreateQueryPool(device, &info, nullptr, &s.pool) != VK_SUCCESS) {
    LOG_INFO("gpuprof: vkCreateQueryPool failed");
    return false;
  }
  s.device = device;
  s.period = props.limits.timestampPeriod;
  s.ts2 = (PFN_vkCmdWriteTimestamp2_t)vkGetDeviceProcAddr(device, "vkCmdWriteTimestamp2");
  if (s.ts2 == NULL)
    s.ts2 = (PFN_vkCmdWriteTimestamp2_t)vkGetDeviceProcAddr(device, "vkCmdWriteTimestamp2KHR");
  s.enabled = 1;
  LOG_INFO("gpuprof: enabled (timestampPeriod=%.3f ns, ring=%d, api=%u.%u)", s.period, (int)RING,
           (unsigned)VK_VERSION_MAJOR(props.apiVersion), (unsigned)VK_VERSION_MINOR(props.apiVersion));
  return true;
}

inline bool enabled() { return state().enabled == 1; }

/* CPU-side stage timers, same enable switch: prepare(), upload() and record()
   are the three blocks of VIDVulkan::Vdp2DrawEnd, so a line shows where the
   CPU time goes next to where the GPU time goes. */
inline double nowMs() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}
inline void cpuAdd(int idx, double ms) { if (state().enabled) state().cpuAcc[idx] += ms; }

inline void mark(VkCommandBuffer cmd, int slot) {
  State &s = state();
  if (!s.enabled) return;
  const uint32_t idx = (s.frame % RING) * SEG_COUNT + (uint32_t)slot;
  if (s.ts2 != NULL) {
    s.ts2(cmd, 0 /* VK_PIPELINE_STAGE_2_NONE */, s.pool, idx);
    return;
  }
  vkCmdWriteTimestamp(cmd, VKGPUPROF_STAGE, s.pool, idx);
}

/* Frame command buffer: reset its six slots, then timestamp the beginning. */
inline void frameBegin(VkCommandBuffer cmd) {
  State &s = state();
  if (!s.enabled) return;
  s.frame++;
  vkCmdResetQueryPool(cmd, s.pool, (s.frame % RING) * SEG_COUNT, SEG_FRAME_END + 1);
  /* Reset the VDP1 pair of the field that is recorded next (it is submitted
     before this field's successor frame), so a field without a sprite pass
     leaves those queries unavailable instead of reporting a stale value. */
  /* 8..12: the VDP1 pair, the atlas-copy mark and the second upload pair.  A
     field that does not make one of those submissions then reports it as
     unavailable instead of returning the value of 64 fields ago. */
  vkCmdResetQueryPool(cmd, s.pool, ((s.frame + 1) % RING) * SEG_COUNT + SEG_VDP1_BEGIN,
                      SEG_UPLOAD1_END - SEG_VDP1_BEGIN + 1);
#ifdef YAB_VK_MARKCOST
  vkCmdResetQueryPool(cmd, s.pool, (s.frame % RING) * SEG_COUNT + SEG_MK0, 8);
#endif
  mark(cmd, SEG_FRAME_BEGIN);
  s.uploadOpen = 0;
  s.uploadN = 0;
}

/* VDP1 sprite pass: belongs to the same field as the upload pair above, i.e. the
   frame this one is recorded for is s.frame + 1. */
inline void vdp1Begin(VkCommandBuffer cmd) {
  State &s = state();
  if (!s.enabled) return;
  const uint32_t base = (s.frame + 1) % RING;
  uint32_t idx = base * SEG_COUNT + SEG_VDP1_BEGIN;
  if (s.ts2 != NULL) { s.ts2(cmd, 0, s.pool, idx); return; }
  vkCmdWriteTimestamp(cmd, VKGPUPROF_STAGE, s.pool, idx);
}

inline void vdp1End(VkCommandBuffer cmd) {
  State &s = state();
  if (!s.enabled) return;
  const uint32_t base = (s.frame + 1) % RING;
  uint32_t idx = base * SEG_COUNT + SEG_VDP1_END;
  if (s.ts2 != NULL) { s.ts2(cmd, 0, s.pool, idx); return; }
  vkCmdWriteTimestamp(cmd, VKGPUPROF_STAGE, s.pool, idx);
}

/* Upload command buffer (submitted before the frame's): reset its two slots,
   then timestamp.  Slot 6/7 are only reset here, so the frame's reset of the
   first six slots cannot run before they are written. */
inline void uploadBegin(VkCommandBuffer cmd) {
  State &s = state();
  if (!s.enabled) return;
  /* The uploads of a field are submitted before the frame command buffer, so
     they belong to the frame that is about to be recorded: s.frame + 1. */
  const unsigned base = (s.frame + 1) % RING;
  if (!s.uploadOpen) {
    vkCmdResetQueryPool(cmd, s.pool, base * SEG_COUNT + SEG_UPLOAD_BEGIN, 2);
    vkCmdResetQueryPool(cmd, s.pool, base * SEG_COUNT + SEG_COPY_END, 1);
    s.uploadOpen = 1;
  }
  const int slot = (s.uploadN == 0) ? SEG_UPLOAD_BEGIN : SEG_UPLOAD1_BEGIN;
  s.uploadN++;
  vkCmdWriteTimestamp(cmd, VKGPUPROF_STAGE, s.pool, base * SEG_COUNT + slot);
}

/* TEMPORARY probe: after the atlas copy block, before f(). */
inline void uploadCopyEnd(VkCommandBuffer cmd) {
  State &s = state();
  if (!s.enabled) return;
  /* Only the second (VDP2) upload carries the atlas copy; the first one's mark
     would be overwritten by it and turn the copy span into nonsense. */
  if (s.uploadN <= 1) return;
  vkCmdWriteTimestamp(cmd, VKGPUPROF_STAGE, s.pool,
                      ((s.frame + 1) % RING) * SEG_COUNT + SEG_COPY_END);
}

inline void uploadEnd(VkCommandBuffer cmd) {
  State &s = state();
  if (!s.enabled) return;
  const int slot = (s.uploadN <= 1) ? SEG_UPLOAD_END : SEG_UPLOAD1_END;
  vkCmdWriteTimestamp(cmd, VKGPUPROF_STAGE, s.pool,
                      ((s.frame + 1) % RING) * SEG_COUNT + slot);
}

/* Reads back the slot of the frame that was submitted 32 fields ago (non
   blocking: an unavailable query is simply skipped) and prints an average
   line every 240 fields. */
inline void afterSubmit() {
  State &s = state();
  if (!s.enabled) return;
  if (s.frame <= 32) { if (s.frame > 0 && (s.frame % 16) == 0) LOG_INFO("gpuprof: warm frame=%u", s.frame); return; }
  const unsigned target = s.frame - 32;
  const unsigned base = (target % RING) * SEG_COUNT;
  if (s.frame == 33) LOG_INFO("gpuprof: first readback frame=%u target=%u base=%u", s.frame, target, base);
  uint64_t data[SEG_COUNT * 2];
  VkResult r = vkGetQueryPoolResults(s.device, s.pool, base, SEG_COUNT,
                                     sizeof(data), data, sizeof(uint64_t) * 2,
                                     VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
  if (s.debugN++ % 240 == 0) {
    LOG_INFO("gpuprof: probe frame=%u target=%u r=%d a=%llu%llu%llu%llu%llu%llu%llu%llu",
             s.frame, target, (int)r, (unsigned long long)data[1], (unsigned long long)data[3],
             (unsigned long long)data[5], (unsigned long long)data[7], (unsigned long long)data[9],
             (unsigned long long)data[11], (unsigned long long)data[13], (unsigned long long)data[15]);
  }
  if (r != VK_SUCCESS && r != VK_NOT_READY) return;
  static const int used[] = { SEG_FRAME_BEGIN, SEG_SETUP_END, SEG_MAIN_END, SEG_PRESENT_END,
                              SEG_FRAME_END, SEG_UPLOAD_BEGIN, SEG_UPLOAD_END, SEG_COPY_END,
                              SEG_PASS_BEGIN };
  const int haveVdp1 = data[SEG_VDP1_BEGIN * 2 + 1] != 0 && data[SEG_VDP1_END * 2 + 1] != 0 &&
                       data[SEG_VDP1_END * 2] >= data[SEG_VDP1_BEGIN * 2];
  const int haveUpload1 = data[SEG_UPLOAD1_BEGIN * 2 + 1] != 0 && data[SEG_UPLOAD1_END * 2 + 1] != 0 &&
                          data[SEG_UPLOAD1_END * 2] >= data[SEG_UPLOAD1_BEGIN * 2];
  for (unsigned i = 0; i < sizeof(used) / sizeof(used[0]); i++) {
    if (data[used[i] * 2 + 1] == 0) return;   /* not all of them are in yet */
  }
#ifdef YAB_VK_MARKCOST
  for (int i = 0; i < 8; i++) {
    if (data[(SEG_MK0 + i) * 2 + 1] == 0) return;   /* the burst is not in yet */
  }
#endif
  static const double k = 1.0 / 1000.0; /* ns -> us */
  s.acc[0] += (double)(data[SEG_UPLOAD_END * 2] - data[SEG_UPLOAD_BEGIN * 2]) * s.period * k;
  /* The copy mark belongs to the second upload, so the span starts there. */
  if (data[SEG_COPY_END * 2 + 1] != 0 && data[SEG_UPLOAD1_BEGIN * 2 + 1] != 0 &&
      data[SEG_COPY_END * 2] >= data[SEG_UPLOAD1_BEGIN * 2])
    s.copyAcc += (double)(data[SEG_COPY_END * 2] - data[SEG_UPLOAD1_BEGIN * 2]) * s.period * k;
  s.acc[1] += (double)(data[SEG_SETUP_END * 2] - data[SEG_FRAME_BEGIN * 2]) * s.period * k;
  s.passBeginAcc += (double)(data[SEG_PASS_BEGIN * 2] - data[SEG_SETUP_END * 2]) * s.period * k;
  s.acc[2] += (double)(data[SEG_MAIN_END * 2] - data[SEG_SETUP_END * 2]) * s.period * k;
  s.acc[3] += (double)(data[SEG_PRESENT_END * 2] - data[SEG_MAIN_END * 2]) * s.period * k;
  s.acc[4] += (double)(data[SEG_FRAME_END * 2] - data[SEG_PRESENT_END * 2]) * s.period * k;
  if (haveUpload1) {
    s.upload1Acc += (double)(data[SEG_UPLOAD1_END * 2] - data[SEG_UPLOAD1_BEGIN * 2]) * s.period * k;
    s.upload1N++;
  }
  if (haveVdp1) {
    s.vdp1Acc += (double)(data[SEG_VDP1_END * 2] - data[SEG_VDP1_BEGIN * 2]) * s.period * k;
    s.vdp1N++;
  }
#ifdef YAB_VK_MARKCOST
  for (int i = 0; i < 8; i++) {
    const int prev = (i == 0) ? SEG_SETUP_END : (SEG_MK0 + i - 1);
    s.mkAcc[i] += (double)(data[(SEG_MK0 + i) * 2] - data[prev * 2]) * s.period * k;
  }
#endif
  s.frames++;
  if (s.frames >= 240) {
    const double n = (double)s.frames;
    const double upB = s.upload1N ? s.upload1Acc / (double)s.upload1N : 0.0;
    /* total = the frame command buffer only (upA + setup + main + present); the
       VDP1 pass and the second upload are submissions of their own and are
       reported separately.  upB is an average per upload, so dividing the sum
       by n adds it as upB/n: a fifth of a microsecond, left as is. */
    LOG_INFO("gpuprof: fields=%u f=%u gpu: upA=%.1f upB=%.1f (copy=%.1f flush=%.1f n=%u) vdp1=%.1fus setup=%.1f pre=%.1f inpass=%.1f main=%.1f present=%.1f total=%.1f | cpu: prepare=%.3fms upload=%.3f record=%.3f | wait: sync=%.3f begin=%.3f upwait=%.3f",
         s.frames, Vdp2FieldSeq(), s.acc[0] / n, upB, s.copyAcc / n, upB - s.copyAcc / n, s.upload1N,
         s.vdp1N ? s.vdp1Acc / (double)s.vdp1N : 0.0,
         s.acc[1] / n, s.passBeginAcc / n, s.acc[2] / n - s.passBeginAcc / n - s.acc[1] / n, s.acc[2] / n, s.acc[3] / n,
         (s.acc[0] + upB + s.acc[1] + s.acc[2] + s.acc[3] + s.acc[4]) / n,
         s.cpuAcc[0] / n, s.cpuAcc[1] / n, s.cpuAcc[2] / n,
         s.cpuAcc[3] / n, s.cpuAcc[4] / n, s.cpuAcc[5] / n);
#ifdef YAB_VK_MARKCOST
    LOG_INFO("gpuprof: markcost mk=%.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f (first=SETUP_END->MK0)",
             s.mkAcc[0] / n, s.mkAcc[1] / n, s.mkAcc[2] / n, s.mkAcc[3] / n,
             s.mkAcc[4] / n, s.mkAcc[5] / n, s.mkAcc[6] / n, s.mkAcc[7] / n);
#endif
    for (int i = 0; i < SEG_COUNT; i++) s.acc[i] = 0.0;
    for (int i = 0; i < 6; i++) s.cpuAcc[i] = 0.0;
    s.frames = 0;
    s.vdp1Acc = 0.0;
    s.passBeginAcc = 0.0;
    s.copyAcc = 0.0;
    s.upload1Acc = 0.0;
    s.upload1N = 0;
    s.vdp1N = 0;
#ifdef YAB_VK_MARKCOST
    for (int i = 0; i < 8; i++) s.mkAcc[i] = 0.0;
#endif
  }
}

} /* namespace VkGpuProf */

#endif /* VK_GPU_PROF_H */

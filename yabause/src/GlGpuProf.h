/*  YabaSanshiro -- GL renderer: GPU timings per draw phase (YAB_GL_PROF=1).

    The GL path draws twice per field: YglRenderVDP1() (sprites into the
    framebuffer) and YglRender() (the VDP2 layers, effects and the final
    composite).  Each phase is bracketed by two GL timestamp queries, so the
    numbers are GPU execution time -- no glFinish(), no wait of any kind.

    Results of a field are read back 16 fields later, non-blocking: a query that
    is not available yet is skipped and retried for the next field.  An average
    line is printed every 240 fields.

    Only the libretro build has the runtime-resolved entry points this needs.  */
#ifndef GL_GPU_PROF_H
#define GL_GPU_PROF_H

#ifdef __LIBRETRO__

#include "libretro/ygl_glproc.h"
#include "libretro/log.h"

/* The emulated field counter, so a window can be paired with the same window of
   another run (Vulkan vs GLES, one save state, same content). */
extern unsigned Vdp2FieldSeq(void);

/* Builds for a front end that cannot pass environment variables (an Android
   app) turn the probe on by default with -DYAB_PROBE_DEFAULT_ON=1. */
#ifndef YAB_PROBE_DEFAULT_ON
#define YAB_PROBE_DEFAULT_ON 0
#endif

#ifndef GL_TIMESTAMP
#define GL_TIMESTAMP 0x8E28
#endif
#ifndef GL_QUERY_RESULT
#define GL_QUERY_RESULT 0x8866
#endif
#ifndef GL_QUERY_RESULT_AVAILABLE
#define GL_QUERY_RESULT_AVAILABLE 0x8867
#endif

#define GLGPUPROF_RING 32
#define GLGPUPROF_MARKS 6

static int glgpu_enabled = -1;
static GLuint glgpu_query[GLGPUPROF_RING][GLGPUPROF_MARKS];
static unsigned glgpu_frame;
static unsigned glgpu_frames;
static double glgpu_acc[4];
/* Resolved at init: the desktop names first, the EXT forms this driver actually
   exports as a fallback. */
static ygl_pfn_querycounter_t glgpu_counter;
static ygl_pfn_getqueryobjectui64v_t glgpu_result;

static void glgpu_init(void)
{
  const char *e = getenv("YAB_GL_PROF");
  glgpu_enabled = (e != NULL) ? (e[0] == '1') : (YAB_PROBE_DEFAULT_ON != 0);
  if (!glgpu_enabled) return;
  glgpu_counter = p_glQueryCounter ? p_glQueryCounter : p_glQueryCounterEXT;
  glgpu_result  = p_glGetQueryObjectui64v ? p_glGetQueryObjectui64v : p_glGetQueryObjectui64vEXT;
  if (p_glGenQueries == NULL || glgpu_counter == NULL || glgpu_result == NULL) {
    glgpu_enabled = 0;
    LOG_INFO("glgpu: timer queries are not available, profile off");
    return;
  }
  memset(glgpu_query, 0, sizeof(glgpu_query));
  p_glGenQueries(GLGPUPROF_RING * GLGPUPROF_MARKS, &glgpu_query[0][0]);
  LOG_INFO("glgpu: enabled");
}

static void glgpu_mark(int i)
{
  if (glgpu_enabled < 0) glgpu_init();
  if (glgpu_enabled <= 0) return;
  glgpu_counter(glgpu_query[glgpu_frame % GLGPUPROF_RING][i], GL_TIMESTAMP);
}

/* Called once per field, after the VDP2 phase was recorded. */
static void glgpu_field_end(void)
{
  GLuint64 ts[GLGPUPROF_MARKS];
  GLuint64 avail;
  unsigned slot;
  int i;

  if (glgpu_enabled < 0) glgpu_init();
  if (glgpu_enabled <= 0) return;

  /* A front end that never presents (the stepping harness) leaves the field's
     commands in the driver's queue, where the queries never complete.  Flush
     only hands them to the GPU; it does not wait. */
  p_glFlush();
  glgpu_frame++;
  if (glgpu_frame <= GLGPUPROF_RING / 2) return;

  slot = (glgpu_frame - GLGPUPROF_RING / 2) % GLGPUPROF_RING;
  for (i = 0; i < GLGPUPROF_MARKS; i++) {
    avail = 0;
    glgpu_result(glgpu_query[slot][i], GL_QUERY_RESULT_AVAILABLE, &avail);
    if (avail == 0) return;                 /* not finished yet, retry next field */
  }
  for (i = 0; i < GLGPUPROF_MARKS; i++)
    glgpu_result(glgpu_query[slot][i], GL_QUERY_RESULT, &ts[i]);

  glgpu_acc[0] += (double)(ts[1] - ts[0]) / 1000.0;   /* VDP1, us */
  glgpu_acc[1] += (double)(ts[3] - ts[2]) / 1000.0;   /* YglRender call, us */
  /* The VDP2 phase submits in pieces: YglQuad() flushes the vertex buffer when
     it fills, which happens while the layers are being built, before YglRender()
     is called.  Only a bracket around the whole phase sees all of it. */
  glgpu_acc[2] += (double)(ts[5] - ts[4]) / 1000.0;   /* whole VDP2 phase, us */
  glgpu_frames++;
  if (glgpu_frames >= 240) {
    const double n = (double)glgpu_frames;
    LOG_INFO("glgpu: fields=%u f=%u vdp1=%.1fus vdp2=%.1fus phase=%.1fus total=%.1fus",
             glgpu_frames, Vdp2FieldSeq(), glgpu_acc[0] / n, glgpu_acc[1] / n, glgpu_acc[2] / n,
             (glgpu_acc[0] + glgpu_acc[2]) / n);
    glgpu_acc[0] = glgpu_acc[1] = glgpu_acc[2] = glgpu_acc[3] = 0.0;
    glgpu_frames = 0;
  }
}

#else

/* Standalone builds do not have the libretro timer-query entry points.
   vidogl.c keeps the profiling hooks as calls; make them no-ops there. */
static inline void glgpu_mark(int i) { (void)i; }
static inline void glgpu_field_end(void) {}

#endif /* __LIBRETRO__ */

#endif /* GL_GPU_PROF_H */

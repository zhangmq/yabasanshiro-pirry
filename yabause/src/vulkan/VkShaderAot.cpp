/*  YabaSanshiro -- libretro: prebuilt SPIR-V lookup, see VkShaderAot.h.

    This translation unit is the only one that includes the generated table, so
    the blob bytes exist once in the binary.
*/

#include "VkShaderAot.h"
#include "VkShaderBlobs.h"
#include "../libretro/log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#if defined(_WIN32)
#include <direct.h>
#define yab_mkdir(p) _mkdir(p)
#else
#include <sys/stat.h>
#include <sys/types.h>
#define yab_mkdir(p) mkdir(p, 0755)
#endif

static unsigned aot_hits = 0;
static unsigned aot_misses = 0;

#ifndef YAB_VK_AOT_ONLY
/* YAB_VK_AOTVERIFY: compile the same text with shaderc and compare it with the
   prebuilt words.  It answers "is the module the table serves the one this
   build would have compiled", which is the only thing that could make the
   driver generate different code (and therefore a different frame time) than a
   build without the table. */
static unsigned aot_verify_same = 0;
static unsigned aot_verify_differ = 0;
int VkShaderCompileToSpirv(int stage, const std::string & text, const char * name,
                           std::vector<uint32_t> * words, long long * elapsed_ms);
#endif

uint64_t VkShaderAotKey(const char * text, size_t len) {
  /* FNV-1a 64: one multiply per byte, and no state, so the same text gives the
     same key in the generator. */
  uint64_t h = 1469598103934665603ULL;
  size_t i;
  for (i = 0; i < len; i++) {
    h ^= (uint64_t)(unsigned char)text[i];
    h *= 1099511628211ULL;
  }
  return h;
}

/* Creates every component of `path` that does not exist yet.  A dump directory
   is a development aid, so a failure here is logged and otherwise ignored. */
static void aot_mkdirs(const char * path) {
  char tmp[512];
  size_t i, n;

  if (path == NULL) return;
  n = strlen(path);
  if (n == 0 || n >= sizeof(tmp)) return;
  memcpy(tmp, path, n + 1);
  for (i = 1; i < n; i++) {
    if (tmp[i] != '/' && tmp[i] != '\\') continue;
    tmp[i] = '\0';
    yab_mkdir(tmp);
    tmp[i] = path[i];
  }
  yab_mkdir(tmp);
}

static void aot_dump(int stage, const char * text, size_t len, uint64_t key) {
  const char * dir = getenv("YAB_VK_SHADERDUMP");
  char path[600];
  FILE * f;

  if (dir == NULL || dir[0] == '\0') return;
  aot_mkdirs(dir);
  snprintf(path, sizeof(path), "%s/%d-%016llx.glsl", dir, stage,
           (unsigned long long)key);
  /* Keep what is already there: the dump accumulates over runs. */
  f = fopen(path, "rb");
  if (f != NULL) {
    fclose(f);
    return;
  }
  f = fopen(path, "wb");
  if (f == NULL) {
    LOG_WARN("aot: cannot write %s", path);
    return;
  }
  if (fwrite(text, 1, len, f) != len) {
    LOG_WARN("aot: short write to %s", path);
  }
  fclose(f);
  LOG_INFO("aot: dumped stage %d, %u bytes, key %016llx", stage,
           (unsigned)len, (unsigned long long)key);
}

void VkShaderAotDumpText(int stage, const char * text, size_t len) {
  aot_dump(stage, text, len, VkShaderAotKey(text, len));
}

int VkShaderAotFind(int stage, const char * text, size_t len,
                    const uint32_t ** code, uint32_t * words) {
  uint64_t key = VkShaderAotKey(text, len);
  int lo = 0;
  int hi = (int)VK_SHADER_BLOB_COUNT - 1;
  int found = -1;

  aot_dump(stage, text, len, key);

  /* Development switch: compare a run that uses the table with one that
     compiles every module, without rebuilding either way. */
  if (getenv("YAB_VK_NOAOT") != NULL) {
    aot_misses++;
    return 0;
  }

  /* The table is sorted by key and then by stage; a text can only be compiled
     for the stage it was built for, so equal keys with another stage are a
     miss as well. */
  while (lo <= hi) {
    int mid = lo + (hi - lo) / 2;
    uint64_t k = kVkShaderBlobIndex[mid].key;
    if (k < key) {
      lo = mid + 1;
    } else if (k > key) {
      hi = mid - 1;
    } else {
      int i;
      found = -1;
      for (i = mid; i >= 0 && kVkShaderBlobIndex[i].key == key; i--) {
        if ((int)kVkShaderBlobIndex[i].stage == stage) {
          found = i;
          break;
        }
      }
      if (found < 0) {
        for (i = mid + 1; i < (int)VK_SHADER_BLOB_COUNT &&
                        kVkShaderBlobIndex[i].key == key; i++) {
          if ((int)kVkShaderBlobIndex[i].stage == stage) {
            found = i;
            break;
          }
        }
      }
      break;
    }
  }

  if (found < 0) {
    aot_misses++;
    if (getenv("YAB_VK_SHADERSTATS") != NULL) {
      LOG_INFO("aot: miss stage %d, %u bytes, key %016llx", stage,
               (unsigned)len, (unsigned long long)key);
    }
    return 0;
  }

  *code = kVkShaderBlobData + kVkShaderBlobIndex[found].offset;
  *words = kVkShaderBlobIndex[found].words;

#ifndef YAB_VK_AOT_ONLY
  if (getenv("YAB_VK_AOTVERIFY") != NULL) {
    std::vector<uint32_t> compiled;
    long long ms = 0;
    if (VkShaderCompileToSpirv(stage, std::string(text, len), "aot-verify",
                               &compiled, &ms) != 0) {
      const bool same = compiled.size() == *words &&
                        memcmp(compiled.data(), *code,
                               *words * sizeof(uint32_t)) == 0;
      if (same) {
        aot_verify_same++;
      } else {
        aot_verify_differ++;
      }
      /* One line per module: a teardown that never happens (the front end can
         be killed) must not swallow the answer. */
      LOG_INFO("aot: verify stage %d, %u words: %s", stage, (unsigned)*words,
               same ? "identical" : "DIFFERS");
    }
  }
#endif

  aot_hits++;
  if (getenv("YAB_VK_SHADERSTATS") != NULL) {
    LOG_INFO("aot: hit  stage %d, %u bytes, key %016llx, %u words", stage,
             (unsigned)len, (unsigned long long)key,
             (unsigned)kVkShaderBlobIndex[found].words);
  }
  return 1;
}

void VkShaderAotReport(void) {
#ifdef YAB_VK_AOT_ONLY
  const char * fallback = "shaderc not linked";
#else
  const char * fallback = "shaderc";
#endif
  LOG_INFO("aot: %u shader(s) from the table, %u compiled (fallback: %s)",
           aot_hits, aot_misses, fallback);
#ifndef YAB_VK_AOT_ONLY
  if (aot_verify_same + aot_verify_differ != 0) {
    LOG_INFO("aot: verify %u identical, %u different", aot_verify_same,
             aot_verify_differ);
  }
#endif
}

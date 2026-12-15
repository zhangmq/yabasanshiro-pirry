/*  YabaSanshiro -- libretro: the one place GLSL becomes SPIR-V at run time.

    Every shader this renderer draws with is prebuilt into the core (see
    VkShaderAot.h); this is the fallback for text the table does not cover yet.
    It exists as a single function for two reasons:

      - the shaderc options (target environment, optimisation level) have to
        match the generator that builds the table, so they live here and not
        copied into every call site;
      - a build can drop shaderc completely (YAB_VK_AOT_ONLY).  Then the twin
        implementation, VkShaderCompileNone.cpp, is linked instead and reports
        the miss instead of compiling: the table is expected to cover every
        shader the game reaches, and a miss there means the table is stale.
*/

#ifndef YAB_VK_SHADER_COMPILE_H
#define YAB_VK_SHADER_COMPILE_H

#include <string>
#include <vector>
#include <stdint.h>

/* Shader stages.  The numeric values are shaderc_shader_kind's, because they
   are also what the prebuilt table stores per entry: a build without shaderc
   has to keep producing the same keys and looking them up the same way.  The
   shaderc implementation static_asserts that the two agree. */
enum {
  VKSC_VERTEX          = 0,
  VKSC_FRAGMENT        = 1,
  VKSC_COMPUTE         = 2,
  VKSC_GEOMETRY        = 3,
  VKSC_TESS_CONTROL    = 4,
  VKSC_TESS_EVALUATION = 5
};

/* Compiles `text` -- the exact bytes that go to shaderc, "#version" line
   included -- for `stage` (a VKSC_* value).  `name` is only used in log lines.
   On success fills `words` with the SPIR-V and returns 1; *elapsed_ms receives
   the time spent so the caller can keep its own log line.  On failure logs the
   compiler message and returns 0 (the caller throws). */
int VkShaderCompileToSpirv(int stage, const std::string & text, const char * name,
                           std::vector<uint32_t> * words, long long * elapsed_ms);

#endif /* YAB_VK_SHADER_COMPILE_H */

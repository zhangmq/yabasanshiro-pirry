/*  YabaSanshiro -- libretro: SPIR-V fallback for builds without shaderc.

    Linked instead of VkShaderCompileShaderc.cpp when the build is configured
    with YAB_VK_AOT_ONLY=ON: the core then carries the prebuilt modules only
    (VkShaderBlobs.h) and does not drag shaderc, SPIRV-Tools and glslang into
    the process.  A text the table does not cover cannot be built at run time,
    so report it clearly: it means the table is stale, not that the game is
    broken.  The text is missing from the build-time corpus; see
    vulkan/aotgen/README.md.
*/

#include "VkShaderCompile.h"
#include "../libretro/log.h"

int VkShaderCompileToSpirv(int stage, const std::string & text, const char * name,
                           std::vector<uint32_t> * words, long long * elapsed_ms) {
  (void)text;
  (void)words;
  *elapsed_ms = 0;
  LOG_WARN("vk: shader '%s' (stage %d) is not in the prebuilt table and this "
           "build has no shaderc; add its text to the shader corpus and rebuild "
           "(vulkan/aotgen/README.md)", name, stage);
  return 0;
}

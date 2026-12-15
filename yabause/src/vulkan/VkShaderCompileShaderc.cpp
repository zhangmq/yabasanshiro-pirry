/*  YabaSanshiro -- libretro: SPIR-V fallback compiled with shaderc.

    This is the only translation unit in the renderer that touches shaderc.
    See VkShaderCompile.h; the generator in aotgen/ has to use the same options,
    which is why they are written down once, here.
*/

#include "VkShaderCompile.h"
#include "../libretro/log.h"

#include "shaderc/shaderc.hpp"

#include <chrono>

using shaderc::Compiler;
using shaderc::CompileOptions;
using shaderc::SpvCompilationResult;

/* The table and the call sites use the VKSC_* ids, which have to be shaderc's. */
static_assert(VKSC_VERTEX          == shaderc_vertex_shader,          "stage id");
static_assert(VKSC_FRAGMENT        == shaderc_fragment_shader,        "stage id");
static_assert(VKSC_COMPUTE         == shaderc_compute_shader,         "stage id");
static_assert(VKSC_GEOMETRY        == shaderc_geometry_shader,        "stage id");
static_assert(VKSC_TESS_CONTROL    == shaderc_tess_control_shader,    "stage id");
static_assert(VKSC_TESS_EVALUATION == shaderc_tess_evaluation_shader, "stage id");

int VkShaderCompileToSpirv(int stage, const std::string & text, const char * name,
                           std::vector<uint32_t> * words, long long * elapsed_ms) {
  const auto started = std::chrono::steady_clock::now();

  Compiler compiler;
  CompileOptions options;
  options.SetOptimizationLevel(shaderc_optimization_level_performance);
#ifdef HAVE_VULKAN
/* SPIR-V for Vulkan from sources that say "#version 310 es": without a target
   environment glslang parses them with profile "none" and rejects the ES
   built-ins ("'double' : not supported with this profile: none").
   Vulkan 1.1 / SPIR-V 1.3 is what libretro_vulkan.h asks a core to request
   ("a core version of 1.1 should be requested"; 1.0 is for legacy cores), and
   the core registers that request in the context negotiation interface
   (Window_libretro.cpp).  The prebuilt table is generated with the same
   targets, so a module from the table and one compiled here stay identical. */
options.SetTargetEnvironment(shaderc_target_env_vulkan,
                               shaderc_env_version_vulkan_1_1);
options.SetTargetSpirv(shaderc_spirv_version_1_3);
#endif

  SpvCompilationResult result = compiler.CompileGlslToSpv(
    text,
    (shaderc_shader_kind)stage,
    name,
    options);

  *elapsed_ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - started).count();

  if (result.GetNumErrors() != 0) {
    LOG_WARN("vk: shader '%s' failed to compile: %s", name,
             result.GetErrorMessage().c_str());
    return 0;
  }

  words->assign(result.cbegin(), result.cend());
  return 1;
}

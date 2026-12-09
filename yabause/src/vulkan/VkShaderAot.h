/*  YabaSanshiro -- libretro: prebuilt SPIR-V for the shaders this renderer
    compiles while it is drawing its first fields.

    Both shader paths in this directory assemble GLSL as plain strings and hand
    it to shaderc the first time a pipeline is needed (VdpPipeline's
    ShaderManager cache, FramebufferRenderer's setupShaders).  The texts are
    static, so the modules they compile to are static too, and on a low-end CPU
    compiling them costs seconds: ~210 ms per module for 27 modules at startup
    on a 0.9 GHz Core m3.

    Those modules are therefore built once, during the build, and shipped in the
    core as a table keyed by the exact text.  The key is FNV-1a 64 over the
    bytes that are handed to shaderc, header included, so the table can never
    serve a stale module: edit a shader and its key stops matching, the lookup
    misses and the runtime compiles the new source with shaderc.  The fallback
    is the pre-AOT behaviour, one compile, only for text nobody has built yet.

    The build generates both halves (see vulkan/aotgen/README.md): the GLSL
    texts are collected from vulkan/VkShaderTexts.cpp, and gen_vk_shader_blobs
    compiles them with the same shaderc options these call sites use.  Nothing
    is committed.

    YAB_VK_SHADERDUMP=<dir> + YAB_VK_SHADERDUMP_ALL=1 write every text the
    renderer enumerates to <dir>/<stage>-<key>.glsl, and
    YAB_VK_AOTVERIFY_ALL=1 reports any text the table does not contain -- that
    is the coverage check on a device.  YAB_VK_SHADERSTATS=1 makes every lookup
    log whether it was a hit.
*/

#ifndef YAB_VK_SHADER_AOT_H
#define YAB_VK_SHADER_AOT_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* FNV-1a 64 over the bytes handed to shaderc (header included). */
uint64_t VkShaderAotKey(const char * text, size_t len);

/* Looks `text` up in the prebuilt table.
   Returns 1 and fills code/words (SPIR-V words) on a hit, 0 on a miss.
   Either way the lookup is counted and, when YAB_VK_SHADERDUMP names a
   directory, the text is written there so the table can be regenerated. */
int VkShaderAotFind(int stage, const char * text, size_t len,
                    const uint32_t ** code, uint32_t * words);

/* Writes `text` to the dump directory when YAB_VK_SHADERDUMP names one, without
   looking it up and without compiling it.  Used to enumerate shader
   combinations that only a game would otherwise reach: the generator then
   builds them into the table so they are covered from the first run. */
void VkShaderAotDumpText(int stage, const char * text, size_t len);

/* Completeness check for the enumeration (YAB_VK_AOTVERIFY_ALL): every text a
   dump writes is also looked up here, without compiling, and the totals are
   logged by the summary below.  A missing entry means the table is stale. */
void VkShaderAotVerifyText(int stage, const char * text, size_t len);

/* One line with the verified/missing totals; the renderer logs it after the
   full enumeration. */
void VkShaderAotVerifySummary(void);

/* One line with the hit/miss totals, logged when the renderer shuts down. */
void VkShaderAotReport(void);

#ifdef __cplusplus
}
#endif

#endif /* YAB_VK_SHADER_AOT_H */

# The prebuilt Vulkan shader table

The libretro core carries the SPIR-V of every shader the Vulkan renderer can
draw with, so it does not need shaderc at run time (about 8.5 MB of libraries)
and never compiles GLSL on the device. Neither the table nor the GLSL corpus is
in git: the build produces both.

```
vulkan/VkShaderTexts.cpp            GLSL texts, no Vulkan/GL header
        |
        |  host c++ (collect_vk_shader_texts.cpp)
        v
<build>/aot/dumps/<stage>-<key>.glsl    267 texts, 186 unique files
        |
        |  host shaderc (gen_vk_shader_blobs.cpp)
        v
<build>/aot/VkShaderBlobs.h             162 entries, 2.1 MiB of SPIR-V
```

`YAB_LIBRETRO_VULKAN_AOT_ONLY=ON` (the default) links the table without a
shaderc fallback; `OFF` keeps the fallback for work on new GLSL.

## Why two tools

The renderer keeps its GLSL in `VkShaderTexts.cpp` because the corpus has to be
produced by a machine with no GPU: CI builds the core, so the enumeration cannot
create a Vulkan device, a pipeline, or even a loader. The module includes only
`<string>`/`<cstdio>`, and `collect_vk_shader_texts` links it with nothing else.
The renderer's constructors take their texts from the same accessors, so the
text the device compiles and the text the table was built from cannot diverge.

## Adding a shader

1. Add the GLSL (or the assembly of an existing text) to
   `vulkan/VkShaderTexts.cpp` and declare an accessor in its header.
2. Use the accessor from the renderer (a pipeline constructor,
   `FramebufferRenderer`, `Vdp1Renderer` or the RBG generator).
3. Add the accessor to the enumeration in
   `aotgen/collect_vk_shader_texts.cpp` with the right stage; for a program a
   draw path picks by name, add it to the table in `VkShaderTexts.cpp` instead
   (`framebufferPrograms` / `framebufferLinePrograms`), which the renderer and
   the collector both walk.
4. Rebuild. The table regenerates when any of those files changes.

## Checking coverage

Run the core with a shaderc build (`YAB_LIBRETRO_VULKAN_AOT_ONLY=OFF`) and

```sh
YAB_VK_SHADERDUMP=/some/dir YAB_VK_SHADERDUMP_ALL=1 YAB_VK_AOTVERIFY_ALL=1
```

The renderer enumerates every pipeline id (both VDP1 polygon modes), the back
and clear pipelines, the framebuffer programs and the whole RBG cross product,
writes each text once, looks each one up, and logs

```
aot-enum: 93 pipeline id(s), 57 generic fallback(s)
aot-verify: 64 text(s) enumerated, 0 not in the table
```

`0 not in the table` is the pass condition. Compute-stage texts are skipped by
the check: the RBG cross product contains pairings that are not valid GLSL by
design, and the generator drops them (24 of the 200 combinations). A failed
*non-compute* text fails the build instead of being dropped silently.

A device run with the same env prints `aot: N shader(s) from the table, 0
compiled`; anything compiled at run time, or a
`shader ... is not in the prebuilt table` line, means the corpus is stale.

`YAB_VK_AOTVERIFY=1` (shaderc build) additionally compiles each text the table
serves and compares the words, which answers "is the prebuilt module the one
this build would have compiled".

## Runtime dumps are still supported

`YAB_VK_SHADERDUMP=<dir>` on a desktop/device run still writes the texts a real
game reached, which is how a missing shader is captured without the
enumeration. Such a directory can be fed to `gen_vk_shader_blobs` directly; it
just is not part of a normal build any more.

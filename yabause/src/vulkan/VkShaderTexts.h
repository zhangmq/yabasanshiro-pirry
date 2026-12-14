/*  YabaSanshiro -- the GLSL texts the Vulkan renderer compiles, see
    VkShaderTexts.cpp.

    Nothing here includes a Vulkan or GL header: the build-time corpus generator
    links this module on the host, so the prebuilt shader table can be produced
    without a GPU and without a driver. */

#ifndef YAB_VK_SHADER_TEXTS_H
#define YAB_VK_SHADER_TEXTS_H

#include <string>
#include <cstddef>

/* VDP2 draw-frame-buffer texts shared with the GL renderer (see the .cpp).
   They keep their historical names and C linkage. */
extern "C" {
extern const char Yglprg_vdp2_drawfb_cram_vulkan_f[];
extern const char Yglprg_vdp2_drawfb_hblank_vulkan_f[];
extern const char Yglprg_vdp2_drawfb_cram_eiploge_vulkan_f[];
extern const char Yglprg_vdp2_drawfb_cram_no_color_col_f[];
extern const char Yglprg_vdp2_drawfb_cram_destalpha_col_f[];
extern const char Yglprg_vdp2_drawfb_cram_less_color_col_f[];
extern const char Yglprg_vdp2_drawfb_cram_equal_color_col_f[];
extern const char Yglprg_vdp2_drawfb_cram_more_color_col_f[];
extern const char Yglprg_vdp2_drawfb_cram_msb_color_col_f[];
extern const char Yglprg_vdp2_drawfb_cram_less_color_add_f[];
extern const char Yglprg_vdp2_drawfb_cram_equal_color_add_f[];
extern const char Yglprg_vdp2_drawfb_cram_more_color_add_f[];
extern const char Yglprg_vdp2_drawfb_cram_msb_color_add_f[];
extern const char Yglprg_vdp2_drawfb_cram_less_color_col_hblank_f[];
extern const char Yglprg_vdp2_drawfb_cram_equal_color_col_hblank_f[];
extern const char Yglprg_vdp2_drawfb_cram_more_color_col_hblank_f[];
extern const char Yglprg_vdp2_drawfb_cram_msb_color_col_hblank_f[];
extern const char Yglprg_vdp2_drawfb_cram_destalpha_col_hblank_f[];
extern const char Yglprg_vdp2_drawfb_line_blend_fv[];
extern const char Yglprg_vdp2_drawfb_line_add_fv[];
extern const char Yglprg_vdp2_drawfb_cram_less_line_dest_alpha_fv[];
extern const char Yglprg_vdp2_drawfb_cram_equal_line_dest_alpha_fv[];
extern const char Yglprg_vdp2_drawfb_cram_more_line_dest_alpha_fv[];
extern const char Yglprg_vdp2_drawfb_cram_msb_line_dest_alpha_fv[];
}


namespace VkShaderTexts {

/* Shared fragments of the VDP2 pipelines: the uniform block every one of them
   declares, and the window test they all call. */
const std::string & vdp2Uniform();
const std::string & fragFuncCheckWindow();

/* The generic program (PG_NORMAL) and the fallback the factory hands out for an
   id with no dedicated class. */
const std::string & pipelineVertex();
const std::string & pipelineFrag();

/* VDP1 stencil clipping (PG_VDP1_SYSTEM_CLIP, PG_VDP1_USER_CLIP). */
const std::string & vdp1SystemClipVertex();
const std::string & vdp1SystemClipFrag();

/* The line-colour programs: VdpLineCol / VdpCramLine. */
const std::string & lineBaseFrag();
const std::string & lineColFrag();
const std::string & cramLineFrag();

/* VDP2 compositing programs. */
const std::string & mosaicFrag();
const std::string & perLineFrag();
const std::string & blurFrag();
const std::string & specialPriorityColorOffsetFrag();
const std::string & backFrag();
const std::string & cramFrag();
const std::string & cramDepthFrag();
const std::string & cramSpecialPriorityFrag();
const std::string & cramAddFrag();

/* Full-screen blit and the window-mask program. */
const std::string & blitVertex();
const std::string & blitFrag();
const std::string & windowVertex();
const std::string & windowFrag();

/* VDP1 polygon programs.  The vertex half depends on whether the ground shading
   pipeline is built for patch input (GPU_TESSERATION): only that data path feeds
   the tessellation stages, so the other modes take the plain vertex shader. */
const std::string & groundVertexPlain();
const std::string & groundVertexTess();
const std::string & groundTessControl();
const std::string & groundTessEvaluation();
const std::string & groundGeometry();
const std::string & groundFrag();
const std::string & groundSpdFrag();
const std::string & meshFrag();
const std::string & halfLuminanceFrag();
const std::string & shadowFrag();
const std::string & glowFrag();

/* VDP2 rotation-background line colour (PG_VDP2_RBG_CRAM_LINE). */
const std::string & rbgCramLineFrag();

/* The clear pass that opens the VDP1 render pass. */
const std::string & clearVertex();
const std::string & clearFrag();

/* The VDP2 draw-frame-buffer programs.  Their preludes and bodies keep their
   historical names (yglshaderes.c declares them extern) because the GL renderer
   draws with the same texts; the composition helpers below are what both the
   Vulkan renderer and the build-time collector use. */
const std::string & framebufferVertex();
const std::string & framebufferShadowFrag();
std::string framebufferProgramText(const char * body, bool hblank);

/* Every draw-frame-buffer program a draw path can select, and the line-colour
   programs setupShaders() assembles on start.  Both the renderer and the
   build-time collector walk these lists. */
struct FramebufferProgram {
  const char * name;
  const char * body;
  bool hblank;
};
const FramebufferProgram * framebufferPrograms(size_t * count);

struct FramebufferLineProgram {
  const char * name;
  const char * first;
  const char * second;
  int blend;
};
const FramebufferLineProgram * framebufferLinePrograms(size_t * count);
std::string framebufferLineProgramBody(const FramebufferLineProgram & p);
std::string framebufferLineProgramText(const FramebufferLineProgram & p);

/* VDP2 rotation background (RBG) compute programs.  rbgPrepare() substitutes
   the workgroup size into the source; the runtime and the collector both call
   it before asking for a text.  The cross product is base x colour x dot. */
void rbgPrepare(int local_size_x, int local_size_y);
size_t rbgBaseCount();
size_t rbgColorCount();
size_t rbgDotCount();
std::string rbgComputeText(size_t base, size_t color, size_t dot);

} /* namespace VkShaderTexts */

#endif /* YAB_VK_SHADER_TEXTS_H */

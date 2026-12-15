/*
        Copyright 2021 devMiyax(smiyaxdev@gmail.com)

This file is part of YabaSanshiro.

        YabaSanshiro is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

YabaSanshiro is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

        You should have received a copy of the GNU General Public License
along with YabaSanshiro; if not, write to the Free Software
Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301  USA
*/

#include "VIDVulkan.h"
#include "VkShaderAot.h"
#include "VIDVulkanCInterface.h"
#include "Window.h"
#include <iostream>
#include <fstream>

#include "TextureManager.h"
#include "VertexManager.h"

#include "VdpPipelineFactory.h"

#include "Vdp1Renderer.h"
#include "WindowRenderer.h"

#include "FramebufferRenderer.h"

#include "Shared.h"
#include "RBGGeneratorVulkan.h"

/* TEMPORARY probe (YAB_BLOCK_PROBE=1): wall time per VDP2 layer build path, so a
   slow scene can be attributed to one code path instead of a whole layer. */
namespace {
struct VkSplitProbe {
  static const int N = 5;
  double ms[N];
  unsigned n[N];
  int on;
  VkSplitProbe() : on(-1) { for (int i = 0; i < N; i++) { ms[i] = 0.0; n[i] = 0; } }
  static double nowMs() {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
  }
  void add(int i, double t0) {
    if (on < 0) { const char *e = getenv("YAB_BLOCK_PROBE"); on = (e != NULL && e[0] != 0 && e[0] != '0'); }
    if (!on) return;
    ms[i] += nowMs() - t0;
    n[i]++;
  }
  void reset() { for (int i = 0; i < N; i++) { ms[i] = 0.0; n[i] = 0; } }
};
VkSplitProbe g_vk_split;

/* TEMPORARY probe (YAB_VK_BLOCK_PROBE=1): how many draws the main pass makes and
   how much screen area they cover per field -- i.e. the overdraw factor.  The
   frame's GPU time is dominated by the VDP2 layer draws, and this tells whether
   that is many full-screen layers or a heavy per-fragment shader. */
struct VkAreaProbe {
  int on;
  unsigned fields;
  double draws, quads, area;
  /* Render passes a field is split into (main + one end/resume pair and one
     offscreen pass per effect layer).  Each split stores and reloads the whole
     colour and depth attachment, so this count is the field's DRAM traffic in
     units of one full attachment. */
  double passes, effects;
  double wins, blends;
  double byid[256];
  /* Same table split by the VDP2 layer that contributed the quads, so it can
     be matched against the GL renderer's per-program id. */
  double byidL[8][256];
  double fb;
  VkAreaProbe() : on(-1), fields(0), draws(0.0), quads(0.0), area(0.0), passes(0.0), effects(0.0),
                  wins(0.0), blends(0.0), fb(0.0) {
    for (int i = 0; i < 256; i++) byid[i] = 0.0;
    for (int l = 0; l < 8; l++) for (int i = 0; i < 256; i++) byidL[l][i] = 0.0;
  }
};
VkAreaProbe g_vk_area;
static inline bool vk_area_on(void) {
  if (g_vk_area.on < 0) {
    const char *e = getenv("YAB_VK_BLOCK_PROBE");
    g_vk_area.on = (e != NULL && e[0] != 0 && e[0] != '0');
  }
  return g_vk_area.on != 0;
}

/* TEMPORARY probe (YAB_BLOCK_PROBE=1): where the per-cell VDP2 polygon work
   goes.  Two buckets per call -- picking the program and filling the layer's
   state, then everything after it (vertex positions, the atlas lookup, texture
   coordinates, the quad append) -- plus how often the program changes, which
   throws the pipeline object away and takes a new one. */
static double g_gp_ms[2];
static unsigned g_gp_calls, g_gp_switches;
static inline int gp_probe_on(void) {
  static int on = -1;
  if (on < 0) {
    const char *e = getenv("YAB_BLOCK_PROBE");
    on = (e != NULL && e[0] != 0 && e[0] != '0');
  }
  return on;
}
static inline double gp_now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}
/* TEMPORARY probe (YAB_BLOCK_PROBE=1): which per-line path the map rasterisers
   take -- the word run, or the generic per-pixel fetch -- and the layer settings
   that decide it, so a slow phase can be attributed to a path instead of a guess. */
static unsigned g_pl_word_lines, g_pl_pixel_lines, g_pl_pixel_px, g_pl_mid_lines;
static int g_pl_mode[6];
static inline void pl_note_mode(const vdp2draw_struct *i) {
  g_pl_mode[0] = i->colornumber;
  g_pl_mode[1] = i->patternwh;
  g_pl_mode[2] = (int)i->cellw;
  g_pl_mode[3] = (int)(i->charaddr & 0x7);
  g_pl_mode[4] = i->specialprimode;
  g_pl_mode[5] = i->islinescroll;
}
/* TEMPORARY probe (YAB_VK_MID_CMP=1): the word run and the middle rung are run
   over the same input and their outputs compared, line by line and, once a
   second, over every flip/start column/run length.  Comparing two runs through
   a dumped image needs a field number both runs reach in the same emulated
   state, and that is not reproducible here; this is. */
static unsigned g_cmp_pairs, g_cmp_bad, g_cmp_logged;
static unsigned g_cmp_sweeps;
static int g_cmp_sweep_go;
static inline int pl_cmp_on(void) {
  static int on = -1;
  if (on < 0) {
    const char *e = getenv("YAB_VK_MID_CMP");
    on = (e != NULL && e[0] == '1');
  }
  return on;
}
struct VkSplitScope {
  int i;
  double t0;
  explicit VkSplitScope(int i_) : i(i_), t0(VkSplitProbe::nowMs()) {}
  ~VkSplitScope() { g_vk_split.add(i, t0); }
};
}

#include "VulkanInitializers.hpp"
#include "VulkanTools.h"
#include "VkGpuProf.h"
#include "../yab_probe.h"

#if defined(__ANDROID__)
#define VK_CHECK_RESULT(f)																				\
{																										\
	VkResult res = (f);																					\
	if (res != VK_SUCCESS)																				\
	{																									\
		LOGE("Fatal : VkResult is \" %s \" in %s at line %d", vks::tools::errorString(res).c_str(), __FILE__, __LINE__); \
		assert(res == VK_SUCCESS);																		\
	}																									\
}
#else
#include <iostream>
#define VK_CHECK_RESULT(f)																				\
{																										\
	VkResult res = (f);																					\
	if (res != VK_SUCCESS)																				\
	{																									\
		std::cout << "Fatal : VkResult is \"" << vks::tools::errorString(res) << "\" in " << __FILE__ << " at line " << __LINE__ << "\n"; \
		assert(res == VK_SUCCESS);																		\
	}																									\
}
#endif

int NanovgVulkanSetDevices(VkDevice device, VkPhysicalDevice gpu, VkRenderPass renderPass, VkCommandBuffer cmdBuffer);


VIDVulkan * VIDVulkan::_instance = nullptr;

extern "C" {

#include "vidogl.h" 
#include "vidshared.h"
#include "debug.h"
#include "vdp2.h"
#include "yabause.h"
#include "ygl.h"
#include "yui.h"
#include "frameprofile.h"

  /* The `interlace backgrounds` core option, owned by the GLES renderer
     (vidogl.c): the same switch, so both backends render the option the same
     way.  Its state is written by Vdp2SetInterlaceHalf() from the front end. */
  int InterlaceHalfActive(void);

  /* vdp2.cpp: TVMD as of VBlank-IN, before the game's VBlank routine.  With the
     decoupled VBlank-IN the renderer runs after ScuSendVBlankIN, so the live
     TVMD can already be the next scene's.  The GLES path (ygles.c YglRender)
     takes its display on/off decision from this latch; the Vulkan path used the
     live register and therefore rendered one field the GL path blanks (a
     stale layer list composited with the next scene's palette). */
  u16 Vdp2TvmdForRender(void);

  /* Window_libretro.cpp: submit on the front end's queue and hand the image
     over.  Declared here (not in the function) because a linkage
     specification is only allowed at namespace scope. */
  /* The frame is recorded here and handed over in YuiSwapBuffers(). */
  void yabLibretroVkFrameRecorded(VkCommandBuffer cmd, unsigned slot);
  extern "C" VkSemaphore yabLibretroVkSlotSemaphore(unsigned slot);

  int VIDVulkanInit(void) { return VIDVulkan::getInstance()->init(); }
  void VIDVulkanDeInit(void) { VIDVulkan::getInstance()->deInit(); }
  void VIDVulkanResize(int originx, int originy, unsigned int w, unsigned int h, int on, int aspect_rate_mode) { VIDVulkan::getInstance()->resize(originx, originy, w, h, on, aspect_rate_mode); }
  int VIDVulkanIsFullscreen(void) { return VIDVulkan::getInstance()->isFullscreen(); }
  int VIDVulkanVdp1Reset(void) { return VIDVulkan::getInstance()->Vdp1Reset(); }
  void VIDVulkanVdp1DrawStart(void) { VIDVulkan::getInstance()->Vdp1DrawStart(); }
  void VIDVulkanVdp1DrawEnd(void) { VIDVulkan::getInstance()->Vdp1DrawEnd(); }
  void VIDVulkanVdp1NormalSpriteDraw(u8 * ram, Vdp1 * regs, u8* back_framebuffer) { VIDVulkan::getInstance()->Vdp1NormalSpriteDraw(ram, regs, back_framebuffer); }
  void VIDVulkanVdp1ScaledSpriteDraw(u8 * ram, Vdp1 * regs, u8* back_framebuffer) { VIDVulkan::getInstance()->Vdp1ScaledSpriteDraw(ram, regs, back_framebuffer); }
  void VIDVulkanVdp1DistortedSpriteDraw(u8 * ram, Vdp1 * regs, u8* back_framebuffer) { VIDVulkan::getInstance()->Vdp1DistortedSpriteDraw(ram, regs, back_framebuffer); }
  void VIDVulkanVdp1PolygonDraw(u8 * ram, Vdp1 * regs, u8* back_framebuffer) { VIDVulkan::getInstance()->Vdp1PolygonDraw(ram, regs, back_framebuffer); }
  void VIDVulkanVdp1PolylineDraw(u8 * ram, Vdp1 * regs, u8* back_framebuffer) { VIDVulkan::getInstance()->Vdp1PolylineDraw(ram, regs, back_framebuffer); }
  void VIDVulkanVdp1LineDraw(u8 * ram, Vdp1 * regs, u8* back_framebuffer) { VIDVulkan::getInstance()->Vdp1LineDraw(ram, regs, back_framebuffer); }
  void VIDVulkanVdp1UserClipping(u8 * ram, Vdp1 * regs) { VIDVulkan::getInstance()->Vdp1UserClipping(ram, regs); }
  void VIDVulkanVdp1SystemClipping(u8 * ram, Vdp1 * regs) { VIDVulkan::getInstance()->Vdp1SystemClipping(ram, regs); }
  void VIDVulkanVdp1LocalCoordinate(u8 * ram, Vdp1 * regs) { VIDVulkan::getInstance()->Vdp1LocalCoordinate(ram, regs); }
  int VIDVulkanVdp2Reset(void) { return VIDVulkan::getInstance()->Vdp2Reset(); }
  void VIDVulkanVdp2DrawStart(void) { VIDVulkan::getInstance()->Vdp2DrawStart(); }
  void VIDVulkanVdp2DrawEnd(void) { VIDVulkan::getInstance()->Vdp2DrawEnd(); }
  void VIDVulkanVdp2DrawScreens(void) { VIDVulkan::getInstance()->Vdp2DrawScreens(); }
  void VIDVulkanVdp2SetResolution(u16 TVMD) { VIDVulkan::getInstance()->Vdp2SetResolution(TVMD); }
  void VIDGetGlSize(int *width, int *height) { VIDVulkan::getInstance()->GetGlSize(width, height); }
  void VIDVulkanVdp1ReadFrameBuffer(u32 type, u32 addr, void * out) { VIDVulkan::getInstance()->Vdp1ReadFrameBuffer(type, addr, out); }
  void VIDVulkanSetFilterMode(int type) { VIDVulkan::getInstance()->SetFilterMode(type); }
  void VIDVulkanSync() { VIDVulkan::getInstance()->Sync(); }
  void VIDVulkanVdp1WriteFrameBuffer(u32 type, u32 addr, u32 val) { VIDVulkan::getInstance()->Vdp1WriteFrameBuffer(type, addr, val); }
  void VIDVulkanVdp1EraseWrite(void) { VIDVulkan::getInstance()->Vdp1EraseWrite(); }
  void VIDVulkanVdp1FrameChange(void) { VIDVulkan::getInstance()->Vdp1FrameChange(); }
  void VIDVulkanSetSettingValue(int type, int value) { VIDVulkan::getInstance()->SetSettingValue(type, value); }
  void VIDVulkanGetNativeResolution(int *width, int *height, int * interlace) { VIDVulkan::getInstance()->GetNativeResolution(width, height, interlace); }
  void VIDVulkanVdp2DispOff(void) { VIDVulkan::getInstance()->Vdp2DispOff(); }
  void VIDVulkanOnUpdateColorRamWord(u32 addr) { VIDVulkan::getInstance()->onUpdateColorRamWord(addr); }
  void VIDVulkanGetScreenshot(void ** outbuf, int * width, int * height) { VIDVulkan::getInstance()->getScreenshot(outbuf, *width, *height); }

  VideoInterface_struct CVIDVulkan = {
    VIDCORE_VULKAN,
    "Vulkan Video Interface",
    VIDVulkanInit,
    VIDVulkanDeInit,
    VIDVulkanResize,
    VIDVulkanIsFullscreen,
    VIDVulkanVdp1Reset,
    VIDVulkanVdp1DrawStart,
    VIDVulkanVdp1DrawEnd,
    VIDVulkanVdp1NormalSpriteDraw,
    VIDVulkanVdp1ScaledSpriteDraw,
    VIDVulkanVdp1DistortedSpriteDraw,
    VIDVulkanVdp1PolygonDraw,
    VIDVulkanVdp1PolylineDraw,
    VIDVulkanVdp1LineDraw,
    VIDVulkanVdp1UserClipping,
    VIDVulkanVdp1SystemClipping,
    VIDVulkanVdp1LocalCoordinate,
    VIDVulkanVdp1ReadFrameBuffer,
    VIDVulkanVdp1WriteFrameBuffer,
    VIDVulkanVdp1EraseWrite,
    VIDVulkanVdp1FrameChange,
    VIDVulkanVdp2Reset,
    VIDVulkanVdp2DrawStart,
    VIDVulkanVdp2DrawEnd,
    VIDVulkanVdp2DrawScreens,
    VIDGetGlSize,
    VIDVulkanSetSettingValue,
    VIDVulkanSync,
    VIDVulkanGetNativeResolution,
    VIDVulkanVdp2DispOff,
    VIDVulkanOnUpdateColorRamWord,
    VIDVulkanGetScreenshot
  };

  extern int YglCalcTextureQ(float   *pnts, float *q);

  vdp2rotationparameter_struct * FASTCALL vdp2rGetKValue2W(vdp2rotationparameter_struct * param, int index);
  vdp2rotationparameter_struct * FASTCALL vdp2rGetKValue1W(vdp2rotationparameter_struct * param, int index);
  vdp2rotationparameter_struct * FASTCALL vdp2rGetKValue2Wm3(vdp2rotationparameter_struct * param, int index);
  vdp2rotationparameter_struct * FASTCALL vdp2rGetKValue1Wm3(vdp2rotationparameter_struct * param, int index);
  vdp2rotationparameter_struct * FASTCALL vdp2RGetParamMode00NoK(vdp2draw_struct * info, int h, int v);
  vdp2rotationparameter_struct * FASTCALL vdp2RGetParamMode00WithK(vdp2draw_struct * info, int h, int v);
  vdp2rotationparameter_struct * FASTCALL vdp2RGetParamMode01NoK(vdp2draw_struct * info, int h, int v);
  vdp2rotationparameter_struct * FASTCALL vdp2RGetParamMode01WithK(vdp2draw_struct * info, int h, int v);
  vdp2rotationparameter_struct * FASTCALL vdp2RGetParamMode02NoK(vdp2draw_struct * info, int h, int v);
  vdp2rotationparameter_struct * FASTCALL vdp2RGetParamMode02WithKA(vdp2draw_struct * info, int h, int v);
  vdp2rotationparameter_struct * FASTCALL vdp2RGetParamMode02WithKAWithKB(vdp2draw_struct * info, int h, int v);
  vdp2rotationparameter_struct * FASTCALL vdp2RGetParamMode02WithKB(vdp2draw_struct * info, int h, int v);
  vdp2rotationparameter_struct * FASTCALL vdp2RGetParamMode03NoK(vdp2draw_struct * info, int h, int v);
  vdp2rotationparameter_struct * FASTCALL vdp2RGetParamMode03WithKA(vdp2draw_struct * info, int h, int v);
  vdp2rotationparameter_struct * FASTCALL vdp2RGetParamMode03WithKB(vdp2draw_struct * info, int h, int v);
  vdp2rotationparameter_struct * FASTCALL vdp2RGetParamMode03WithK(vdp2draw_struct * info, int h, int v);
  int Vdp2SetGetColor(vdp2draw_struct * info);

  extern Vdp2 * fixVdp2Regs;


  // Do not name these after the entry points: vkCmdSetStencilTestEnable and
  // vkCmdSetStencilOp are Vulkan 1.3 core functions exported by libvulkan, and a
  // default-visibility global of that name is interposed by the loader as soon
  // as the renderer lives in a shared object (the core).  The assignment below
  // would then write into the loader's read-only text and fault.  Internal
  // linkage plus a pfn- name keeps the storage private.
  static PFN_vkCmdSetStencilTestEnableEXT pfnCmdSetStencilTestEnableEXT = 0;
  static PFN_vkCmdSetStencilOpEXT pfnCmdSetStencilOpEXT = 0;

}


VIDVulkan::VIDVulkan()
{
  vdp2width = 320;
  vdp2height = 240;
  SetSaturnResolution(vdp2width, vdp2height);
  crammutex = NULL; 
  pipleLineNBG0 = NULL;
  pipleLineNBG1 = NULL;
  pipleLineNBG2 = NULL;
  pipleLineNBG3 = NULL;
  pipleLineRBG0 = NULL;
  frameCount = 0;
  pipleLineFactory = NULL;
  polygonMode = PERSPECTIVE_CORRECTION;
  layers.reserve(10);
}


VIDVulkan::~VIDVulkan()
{
}

#include <set>
using std::set;

std::set<std::string> get_supported_extensions() {
  uint32_t count;
  vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr); //get number of extensions
  std::vector<VkExtensionProperties> extensions(count);
  vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data()); //populate buffer
  std::set<std::string> results;
  for (auto & extension : extensions) {
    results.insert(extension.extensionName);
  }
  return results;
}

int VIDVulkan::init(void)
{
  int rtn;
  if ((rtn = VulkanScene::init()) != 0) {
    return rtn;
  }

  crammutex = YabThreadCreateMutex();
  pipleLineFactory = new VdpPipelineFactory();

  cram.create(this, 2048, 1);
  lineColor.create(this, 512, 9);
  backColor.create(this, 512, 1);

  tm = new TextureManager(this);
  tm->init(512, 1024);

  vm = new VertexManager(this);
  vm->init(1024 * 128);

  vdp1 = new Vdp1Renderer(_device_width, _device_height, this);
  /* Apply the configured mode now: the setting handler only propagates a
     *change*, and a renderer created while the mode already equals the default
     used to keep whatever was in the field (uninitialised). */
  vdp1->setPolygonMode(polygonMode);
  Vdp1GroundShading::polygonMode = polygonMode;
  vdp1->setUp();

  windowRenderer = new WindowRenderer(vdp2width, vdp2height, this);
  windowRenderer->setUp();

  fbRender = new FramebufferRenderer(this);
  fbRender->setup();

  rbgGenerator = new RBGGeneratorVulkan();
  rbgGenerator->init(this, _device_width, _device_height);

  pipleLineFactory->setRenderPath(getRenderPass());

  backPiepline = new VdpBack(this, tm, vm);
  backPiepline->setRenderPass(getRenderPass());
  backPiepline->createGraphicsPipeline();
  if (getenv("YAB_VK_SHADERDUMP_ALL") != NULL) {
    /* Enumerate every shader this renderer can ask for, not only the ones a
       test game happened to reach: every pipeline id the factory knows (in both
       VDP1 polygon modes, because the tessellation texts are chosen in the
       constructor), the back pipeline and the VDP1 clear pass.  The framebuffer
       and RBG generators dump their own texts from their setups (both run above
       this point), and the summary reports how many of the dumped texts the
       built table does not contain. */
    backPiepline->dumpShaderTexts();
    pipleLineFactory->dumpAllShaderTexts(this, tm, vm);
    const int saved_polygon_mode = Vdp1GroundShading::polygonMode;
    Vdp1GroundShading::polygonMode = GPU_TESSERATION;
    pipleLineFactory->dumpAllShaderTexts(this, tm, vm);
    Vdp1GroundShading::polygonMode = saved_polygon_mode;
    vdp1->dumpShaderTexts();
    VkShaderAotVerifySummary();
  }

  std::set<std::string> exts = get_supported_extensions();

  const VkDevice device = _renderer->GetVulkanDevice();
  pfnCmdSetStencilTestEnableEXT = (PFN_vkCmdSetStencilTestEnableEXT)vkGetDeviceProcAddr(device, "vkCmdSetStencilTestEnableEXT");
  pfnCmdSetStencilOpEXT = (PFN_vkCmdSetStencilOpEXT)vkGetDeviceProcAddr(device, "vkCmdSetStencilOpEXT");

  generateOffscreenRenderer();

  createCommandPool();

  g_rgb0.async = 0;
  g_rgb0.rgb_type = 0;
  g_rgb0.vdp2_sync_flg = -1;
  g_rgb0.rotate_mval_h = 1.0;
  g_rgb0.rotate_mval_v = 1.0;
  g_rgb1.async = 0;
  g_rgb1.rgb_type = 0x04;
  g_rgb1.vdp2_sync_flg = -1;
  g_rgb1.rotate_mval_h = 1.0;
  g_rgb1.rotate_mval_v = 1.0;

  return 0;
}

void VIDVulkan::deInit(void)
{
#ifdef __LIBRETRO__
  /* Everything below destroys objects a submitted command buffer may still be
     using.  The front end does not fence the core's submissions for it, so wait
     for the device once, through the helper that holds lock_queue, before the
     first destroy.  The per-object waits this path used to have are gone. */
  yabLibretroVkDeviceWaitIdle(getDevice());
#endif

  if (vdp1 != nullptr) {
    delete vdp1;
    vdp1 = nullptr;
  }

  if (windowRenderer != nullptr) {
    delete windowRenderer;
    windowRenderer = nullptr;
  }

  if (rbgGenerator != nullptr) {
    delete rbgGenerator;
    rbgGenerator = nullptr;
  }

  if (backPiepline != nullptr) {
    delete backPiepline;
    backPiepline = nullptr;
  }

  deleteOfscreenPath();
  freeSubRenderTarget();
  /* The effect programs: the layer and blit pipelines are owned by the factory,
     these four are the renderer's own (see generateOffscreenRenderer). */
  for (int b = 0; b < BLIT_BLEND_COUNT; b++) {
    if (offscreenRenderer.mosaic[b] != nullptr) {
      delete offscreenRenderer.mosaic[b];
      offscreenRenderer.mosaic[b] = nullptr;
    }
  }
  if (offscreenRenderer.perline != nullptr) {
    delete offscreenRenderer.perline;
    offscreenRenderer.perline = nullptr;
  }
  if (offscreenRenderer.perlineDestination != nullptr) {
    delete offscreenRenderer.perlineDestination;
    offscreenRenderer.perlineDestination = nullptr;
  }
  for (int b = 0; b < BLIT_BLEND_COUNT; b++) {
    if (offscreenRenderer.blur[b] != nullptr) {
      delete offscreenRenderer.blur[b];
      offscreenRenderer.blur[b] = nullptr;
    }
  }
  if (field_resume_pass != VK_NULL_HANDLE) {
    vkDestroyRenderPass(getDevice(), field_resume_pass, nullptr);
    field_resume_pass = VK_NULL_HANDLE;
  }

  if (vm != nullptr) {
    delete vm;
    vm = nullptr;
  }

  if (tm != nullptr) {
    delete tm;
    tm = nullptr;
  }

  if (crammutex != NULL) {
    YabThreadFreeMutex(crammutex);
    crammutex = NULL;
  }


  if (pipleLineNBG0 != NULL) {
    pipleLineFactory->garbage(pipleLineNBG0);
    pipleLineNBG0 = NULL;
  }

  if (pipleLineNBG1 != NULL) {
    pipleLineFactory->garbage(pipleLineNBG1);
    pipleLineNBG1 = NULL;
  }
  if (pipleLineNBG2 != NULL) {
    pipleLineFactory->garbage(pipleLineNBG2);
    pipleLineNBG2 = NULL;
  }
  if (pipleLineNBG3 != NULL) {
    pipleLineFactory->garbage(pipleLineNBG3);
    pipleLineNBG3 = NULL;
  }

  if (pipleLineRBG0 != NULL) {
    pipleLineFactory->garbage(pipleLineRBG0);
    pipleLineRBG0 = NULL;
  }

  if (pipleLineFactory != nullptr) {
    delete pipleLineFactory;
    pipleLineFactory = nullptr;
  }
  ShaderManager::free();

  VulkanScene::deInit();

  delete this;
  _instance = nullptr;

}

void VIDVulkan::resize(int originx, int originy, unsigned int w, unsigned int h, int on, int aspect_rate_mode)
{
  this->_renderer->getWindow()->resize(w, h);
  _device_width = w;
  _device_height = h;

  isFullScreen = on;
  /* These three were parameter-to-itself (the parameters shadow the members),
     so the caller's values never reached the object: originx/originy kept
     whatever they had and aspect_rate_mode stayed at its default. */
  this->originx = originx;
  this->originy = originy;
  this->aspect_rate_mode = (ASPECT_RATE_MODE)aspect_rate_mode;

  int tmpw = vdp2width;
  int tmph = vdp2height;
  vdp2width = 0;   // to force update 
  vdp2height = 0;
  SetSaturnResolution(tmpw, tmph);
}

int VIDVulkan::isFullscreen(void)
{
  return isFullScreen;
}

int VIDVulkan::Vdp1Reset(void)
{
  return 0;
}

void VIDVulkan::Vdp1DrawStart(void)
{
  if (rebuildPipelines == 1) {
    pipleLineFactory->dicardAllPielines();
#ifdef __LIBRETRO__
    /* The VDP1 objects built by the port share one pipeline per id, so a new
       object would keep borrowing the pipeline built for the previous polygon
       mode; the standalone does not share and keeps its old path. */
    vdp1->discardPipelines();
#endif
    vdp1->setPolygonMode(polygonMode);
    Vdp1GroundShading::polygonMode = polygonMode;
    /* One-shot.  The flag used to stay set, so every VDP1 frame discarded the
       pipeline sets again -- and dicardAllPielines() drops them without deleting
       (they may still be referenced by a submission in flight), i.e. the whole
       free list leaked once per frame. */
    rebuildPipelines = 0;
  }

  vdp1->drawStart();
}

void VIDVulkan::Vdp1DrawEnd(void)
{
  vdp1->drawEnd();
}

void VIDVulkan::Vdp1NormalSpriteDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer)
{
  vdp1->NormalSpriteDraw(ram, regs, back_framebuffer);
}

void VIDVulkan::Vdp1ScaledSpriteDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer)
{
  vdp1->ScaledSpriteDraw(ram, regs, back_framebuffer);
}

void VIDVulkan::Vdp1DistortedSpriteDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer)
{
  vdp1->DistortedSpriteDraw(ram, regs, back_framebuffer);
}

void VIDVulkan::Vdp1PolygonDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer)
{
  vdp1->PolygonDraw(ram, regs, back_framebuffer);
}

void VIDVulkan::Vdp1PolylineDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer)
{
  vdp1->PolylineDraw(ram, regs, back_framebuffer);
}

void VIDVulkan::Vdp1LineDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer)
{
  vdp1->LineDraw(ram, regs, back_framebuffer);
}

void VIDVulkan::Vdp1UserClipping(u8 * ram, Vdp1 * regs)
{
  vdp1->UserClipping(ram, regs);
}

void VIDVulkan::Vdp1SystemClipping(u8 * ram, Vdp1 * regs)
{
  vdp1->SystemClipping(ram, regs);
}

void VIDVulkan::Vdp1LocalCoordinate(u8 * ram, Vdp1 * regs)
{
  vdp1->LocalCoordinate(ram, regs);
}

int VIDVulkan::Vdp2Reset(void)
{
  return 0;
}

/* Per-field tick for the slot raster skip; defined with that state below. */
static void VkRsField(void);

void VIDVulkan::Vdp2DrawStart(void)
{
  VkRsField();
  fixVdp2Regs = Vdp2RestoreRegs(0, Vdp2LinesRender);
  if (fixVdp2Regs == NULL) fixVdp2Regs = Vdp2Regs;
  memcpy(&_baseVdp2Regs, fixVdp2Regs, sizeof(Vdp2));
  fixVdp2Regs = &_baseVdp2Regs;
  ::fixVdp2Regs = &_baseVdp2Regs;
  /* Test hook: YAB_VDP2_FORCE=mz:0x3301,cc:0xA (see Vdp2ApplyDebugOverrides). */
  Vdp2ApplyDebugOverrides(&_baseVdp2Regs);
  Vdp2SetResolution(fixVdp2Regs->TVMD);
  if (rebuildFrameBuffer) {
    /* A Saturn mode change rebuilds the command pool, the offscreen targets and
       the sub-render-target.  Both this field's predecessors may still be on the
       GPU -- the front end does not fence our submits for us -- and freeing or
       resetting pending objects is what "vkFreeCommandBuffers: ... is in use"
       catches.  Once per mode change, not per frame. */
    yabLibretroVkDeviceWaitIdle(getDevice());
    createCommandPool();
    vdp1->changeResolution(renderWidth, renderHeight);
    vdp1->setVdp2Resolution(vdp2width, vdp2height);
    windowRenderer->changeResolution(vdp2width, vdp2height);
    generateOffscreenPath(vdp2width, vdp2height);
    if (resolutionMode == RES_NATIVE) {
      freeSubRenderTarget();
    }
    else {
      freeSubRenderTarget();
      generateSubRenderTarget(renderWidth, renderHeight);
    }
    rebuildFrameBuffer = 0;
  }
#ifndef __LIBRETRO__
  /* Standalone: the swapchain acquire paces this, and one pool holds every
     slot's buffer.  A libretro core must not reset buffers it cannot prove are
     finished (Window::BeginRender waits the slot's own fence first), so there
     only the slot that is about to be recorded is reset, in Vdp2DrawEnd. */
  vkResetCommandPool(getDevice(), this->_command_pool, 0);
#endif
  /* reset() already drops the cache when persistence is off; with it on the cache
     and the atlas positions survive the field (that is the whole point). */
  tm->reset();
  vm->reset();
}

/* TEMPORARY probe: how many layer draws carry a window this field set, so a
   log says whether the content reaches the per-fragment window test at all. */
static unsigned s_win_draws;

void VIDVulkan::Vdp2DrawEnd(void)
{
  if (_renderer == nullptr) return;
  const VkDevice device = _renderer->GetVulkanDevice();
  if (device == VK_NULL_HANDLE) return;

  VkGpuProf::init(device, getPhysicalDevice());
  const double t0_ = VkGpuProf::nowMs();

  /* TEMPORARY probe (skipfb / skipshadow / skiplayers / skipback): drop one
     draw group of the main pass to attribute the GPU time it costs; the picture
     is wrong on purpose.  The same four names work in the GLES renderer, so a
     bucket can be dropped on either side and the two numbers compared. */
  const int skip_fb     = yab_probe_flag("skipfb");
  const int skip_shadow = yab_probe_flag("skipshadow");
  const int skip_layers = yab_probe_flag("skiplayers");
  const int skip_one_layer = yab_probe_int("skipL", -1);

  /* TEMPORARY probe (YAB_VK_MID_CMP=1): report the last 60 fields of run
     comparisons and arm the next sweep. */
  if (pl_cmp_on()) {
    static unsigned cmp_fields;
    if (++cmp_fields % 60 == 0) {
      LOG_INFO("vkcmp: pairs=%u mismatches=%u sweeps=%u (last 60 fields)",
               g_cmp_pairs, g_cmp_bad, g_cmp_sweeps);
      g_cmp_pairs = g_cmp_bad = 0;
      g_cmp_sweeps = 0;
      g_cmp_sweep_go = 1;
    }
  }

  /* Fill the per-line buffer before the upload command buffer below: its
     flush() uploads what prepareFrame() wrote, and the render pass must not
     contain a vkCmdCopyBufferToImage. */
  fbRender->prepareFrame(fixVdp2Regs);

  backPiepline->moveToVertexBuffer();
  backPiepline->setSampler(VdpPipeline::bindIdTexture, backColor.imageView, backColor.sampler);

  for (uint32_t i = 0; i < layers.size(); i++) {
    for (uint32_t j = 0; j < layers[i].size(); j++) {
      layers[i][j]->moveToVertexBuffer();

      if (layers[i][j]->interuput_texture != VK_NULL_HANDLE) {
        layers[i][j]->setSampler(VdpPipeline::bindIdTexture, layers[i][j]->interuput_texture, tm->getTextureSampler());
        layers[i][j]->setSampler(VdpPipeline::bindIdLine, tm->geTextureImageView(), tm->getTextureSampler());
      }
      else {
        layers[i][j]->setSampler(VdpPipeline::bindIdTexture, tm->geTextureImageView(), tm->getTextureSampler());
        layers[i][j]->setSampler(VdpPipeline::bindIdLine, lineColor.imageView, lineColor.sampler);
      }
      layers[i][j]->setSampler(VdpPipeline::bindIdColorRam, getCramImageView(), getCramSampler());


    }
  }

  VkGpuProf::cpuAdd(0, VkGpuProf::nowMs() - t0_);
  const double t1_ = VkGpuProf::nowMs();
  /* TEMPORARY probe (YAB_VK_UPSKIP=cram|line|back|vm|window|fbperline|perline):
     drop one flush call so its share of the upload segment becomes visible.  The
     picture goes wrong on purpose; the upload span is unaffected by that. */
  static const char *upskip = getenv("YAB_VK_UPSKIP");
  auto sk_ = [](const char *n) { return upskip != NULL && strstr(upskip, n) != NULL; };
  tm->updateTextureImage([&](VkCommandBuffer commandBuffer)
  {
    if (!sk_("cram")) updateColorRam(commandBuffer);
    if (!sk_("line")) lineColor.update(this, commandBuffer);
    if (!sk_("back")) backColor.update(this, commandBuffer);
    if (!sk_("vm")) vm->flush(commandBuffer);
    if (!sk_("window")) windowRenderer->upload(commandBuffer);
    if (!sk_("fbperline")) fbRender->flush(commandBuffer);

    if (!sk_("perline")) {
      for (uint32_t i = 0; i < layers.size(); i++) {
        for (uint32_t j = 0; j < layers[i].size(); j++) {
          if (layers[i][j]->lineTexture != 0) {
            if (perline[0].imageView == layers[i][j]->lineTexture) perline[0].update(this, commandBuffer);
            if (perline[1].imageView == layers[i][j]->lineTexture) perline[1].update(this, commandBuffer);
            if (perline[2].imageView == layers[i][j]->lineTexture) perline[2].update(this, commandBuffer);
            if (perline[3].imageView == layers[i][j]->lineTexture) perline[3].update(this, commandBuffer);
            if (perline[4].imageView == layers[i][j]->lineTexture) perline[4].update(this, commandBuffer);
          }
        }
      }
    }
  }
  );

  fbRender->setFrameBuffer(vdp1->getFrameBufferImage());
  fbRender->setColorRam(cram.imageView);
  fbRender->setLineColor(lineColor.imageView);
  VkGpuProf::cpuAdd(1, VkGpuProf::nowMs() - t1_);
  const double t2_ = VkGpuProf::nowMs();

  static auto startTime = std::chrono::high_resolution_clock::now();
  auto currentTime = std::chrono::high_resolution_clock::now();
  float time = std::chrono::duration<float, std::chrono::seconds::period>(currentTime - startTime).count();


  const double tw_ = VkGpuProf::nowMs();
  int fi = _renderer->getWindow()->BeginRender();
  VkGpuProf::cpuAdd(4, VkGpuProf::nowMs() - tw_);


  VkCommandBufferBeginInfo command_buffer_begin_info{};
  command_buffer_begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  command_buffer_begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

  VkRect2D render_area{};
  render_area.offset.x = 0;
  render_area.offset.y = 0;
  render_area.extent = _renderer->getWindow()->GetVulkanSurfaceSize();
  /* TEMPORARY probe (tinyarea): shrink the pass's render area, to see whether
     what a pass costs outside its draws follows the pixel count or is a fixed
     per-pass price.  The picture is wrong on purpose. */
  if (yab_probe_flag("tinyarea")) {
    render_area.extent.width = 8;
    render_area.extent.height = 8;
  }

  std::array<VkClearValue, 2> clear_values{};
  clear_values[1].depthStencil.depth = 0.0f;
  clear_values[1].depthStencil.stencil = 0;
  clear_values[0].color.float32[0] = 0.0;
  clear_values[0].color.float32[1] = 0.0;
  clear_values[0].color.float32[2] = 0.0;
  clear_values[0].color.float32[3] = 0.0f;

  /* A VDP2 effect layer ends this pass in the middle of the field and resumes
     it with a pass that loads the depth (that is how the priority staircase
     crosses an effect), so only such a field needs the depth stored.  Every
     other field renders through the same pass with depth storeOp = DONT_CARE:
     same attachments, same subpass, so the pipelines stay compatible. */
  bool field_needs_depth_store = false;
  for (size_t bi = 0; bi < layers.size() && !field_needs_depth_store; bi++)
    for (size_t li = 0; li < layers[bi].size(); li++)
      if (layers[bi][li] != NULL && layers[bi][li]->effect != VdpPipeline::LAYER_EFFECT_NONE) {
        field_needs_depth_store = true;
        break;
      }

  /* TEMPORARY probe: which pass a field takes, so a test disc can tell whether
     its content reaches the effect-layer path at all.  One line per 240 fields. */
  {
    static unsigned eff_n, eff_fields, eff_prev;
#ifdef YAB_VK_LOG_PASSES
    static unsigned pass_n;
    pass_n++;
#endif
    eff_fields++;
    if (field_needs_depth_store) eff_n++;
    if ((eff_fields % 240) == 0) {
      if (eff_n != eff_prev) {
        LOG_INFO("vkr: effect fields %u/%u of the last 240", eff_n, 240u);
        eff_prev = eff_n;
      }
#ifdef YAB_VK_LOG_PASSES
      LOG_INFO("vkr: composite passes %u of the last 240 fields", pass_n);
      pass_n = 0;
#endif
      LOG_INFO("vkr: window layers %u of the last 240 fields, pass variant %d",
               s_win_draws, _renderer->getWindow()->GetVulkanPassVariant(false));
      /* TEMPORARY probe: cumulative pipeline-creation cost, so two launches can
         be compared (does the driver cache pipelines across launches?). */
      {
        static int pipe_prev = -1;
        if (yab_pipe_n != pipe_prev) {
          LOG_INFO("vkr: %d pipelines created, %.1f ms spent creating them",
                   yab_pipe_n, yab_pipe_ms);
          pipe_prev = yab_pipe_n;
          /* Persist here as well as at close: a front end that ends the process
             with a signal (or an app that gets force-stopped) never runs the
             destructor, and the whole point of the blob is the next launch. */
          yabVkPipelineCacheSave(device);
        }
      }
      s_win_draws = 0;
      eff_n = 0;
    }
  }

  VkRenderPassBeginInfo render_pass_begin_info{};
  render_pass_begin_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
  {
    /* One pass per depth variant (see Window::GetVulkanPassVariant); the
       pipelines are compatible with all of them. */
    int variant = _renderer->getWindow()->GetVulkanPassVariant(field_needs_depth_store);
    render_pass_begin_info.renderPass = _renderer->getWindow()->GetVulkanRenderPassVariant(variant);
    render_pass_begin_info.framebuffer = _renderer->getWindow()->GetVulkanFramebufferVariant(variant);
  }
  render_pass_begin_info.renderArea = render_area;
  render_pass_begin_info.clearValueCount = clear_values.size();
  render_pass_begin_info.pClearValues = clear_values.data();


#ifdef __LIBRETRO__
  /* This slot's buffer was handed to the front end, and the front end hands a
     slot back only once the frame that used it is done -- so it is finished and
     can be re-recorded on its own.  No pool-wide reset: it would touch the other
     two slots, which may still be in flight. */
  vkResetCommandBuffer(_command_buffers[fi], 0);
#endif
  vkBeginCommandBuffer(_command_buffers[fi], &command_buffer_begin_info);
  VkGpuProf::frameBegin(_command_buffers[fi]);

  /* Display on/off for this field comes from the VBlank-IN latch, not the live
     register: with the decoupled VBlank-IN the game's own VBlank routine runs
     before the renderer, so the live TVMD can already be the next scene's.
     Reading it live rendered one field with the previous scene's layer list and
     the new scene's palette (a one-frame flash at scene changes); the GLES path
     takes the same decision from Vdp2TvmdForRender() in YglRender. */
  if ((Vdp2TvmdForRender() & 0x8000) == 0) {

    VkRenderPassBeginInfo render_pass_begin_info{};
    render_pass_begin_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    render_pass_begin_info.renderPass = _renderer->getWindow()->GetVulkanRenderPass();
    render_pass_begin_info.framebuffer = _renderer->getWindow()->GetVulkanActiveFramebuffer();
    render_pass_begin_info.renderArea = render_area;
    render_pass_begin_info.clearValueCount = clear_values.size();
    render_pass_begin_info.pClearValues = clear_values.data();
    vkCmdBeginRenderPass(_command_buffers[fi], &render_pass_begin_info, VK_SUBPASS_CONTENTS_INLINE);
#ifndef __LIBRETRO__
    /* Standalone OSD only: the libretro port reports messages through the front
       end and never initialises OSD. */
    NanovgVulkanSetDevices(device, this->getPhysicalDevice(), _renderer->getWindow()->GetVulkanRenderPass(), _command_buffers[fi]);
    OSDDisplayMessages(NULL, 0, 0);
#endif
    vkCmdEndRenderPass(_command_buffers[fi]);

  }
  else {

    VkGpuProf::mark(_command_buffers[fi], VkGpuProf::SEG_SETUP_END);
#ifdef YAB_VK_MARKCOST
    /* TEMPORARY probe: eight timestamps with nothing between them, to measure
       what a mark costs by itself.  Outside any render pass, like every other
       mark, so the driver keeps them. */
    for (int i = 0; i < 8; i++)
      VkGpuProf::mark(_command_buffers[fi], VkGpuProf::SEG_MK0 + i);
#endif
    VkRenderPass field_pass = _renderer->getWindow()->GetVulkanRenderPassVariant(
        _renderer->getWindow()->GetVulkanPassVariant(field_needs_depth_store));
    if (resolutionMode != RES_NATIVE) {
      VkRect2D tmp_render_area{};
      tmp_render_area.offset.x = 0;
      tmp_render_area.offset.y = 0;
      tmp_render_area.extent.width = renderWidth;
      tmp_render_area.extent.height = renderHeight;

      VkRenderPassBeginInfo tmp_render_pass_begin_info{};
      tmp_render_pass_begin_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
      tmp_render_pass_begin_info.renderPass = subRenderTarget.renderPass;
      tmp_render_pass_begin_info.framebuffer = subRenderTarget.frameBuffer;
      tmp_render_pass_begin_info.renderArea = tmp_render_area;
      tmp_render_pass_begin_info.clearValueCount = clear_values.size();
      tmp_render_pass_begin_info.pClearValues = clear_values.data();
      vkCmdBeginRenderPass(_command_buffers[fi], &tmp_render_pass_begin_info, VK_SUBPASS_CONTENTS_INLINE);
      field_pass = subRenderTarget.renderPass;

    }
    else {
      vkCmdBeginRenderPass(_command_buffers[fi], &render_pass_begin_info, VK_SUBPASS_CONTENTS_INLINE);
    }
    if (vk_area_on()) g_vk_area.passes += 1.0;
    VkGpuProf::mark(_command_buffers[fi], VkGpuProf::SEG_PASS_BEGIN);

    auto c = vk::CommandBuffer(_command_buffers[fi]);
    /* Plain Vulkan structs: an effect layer hands them to its helper, which
       re-applies them to the pass that resumes the field. */
    VkViewport viewport = {};
    VkRect2D scissor = {};
    if (resolutionMode != RES_NATIVE) {
      viewport.width = renderWidth;
      viewport.height = renderHeight;
      viewport.x = 0;
      viewport.y = 0;
      viewport.minDepth = 0.0f;
      viewport.maxDepth = 1.0f;
      vkCmdSetViewport(_command_buffers[fi], 0, 1, &viewport);

      scissor.extent.width = renderWidth;
      scissor.extent.height = renderHeight;
      scissor.offset.x = 0;
      scissor.offset.y = 0;
      vkCmdSetScissor(_command_buffers[fi], 0, 1, &scissor);

    }
    else {
      viewport.width = renderWidth;
      viewport.height = renderHeight;
      viewport.x = originx;
      viewport.y = originy;
      viewport.minDepth = 0.0f;
      viewport.maxDepth = 1.0f;
      vkCmdSetViewport(_command_buffers[fi], 0, 1, &viewport);

      scissor.extent.width = renderWidth;
      scissor.extent.height = renderHeight;
      scissor.offset.x = originx;
      scissor.offset.y = originy;
      vkCmdSetScissor(_command_buffers[fi], 0, 1, &scissor);
    }


    /* TEMPORARY probe (YAB_VK_HALF_RES=1): rasterise at half width and height
       (a quarter of the fragments) in the same target, to test whether the pass
       cost follows the rasterised area.  The picture is wrong on purpose. */
    { static int on = -1;
      if (on < 0) { const char *e = getenv("YAB_VK_HALF_RES"); on = (e != NULL && e[0] == '1'); }
      if (on) {
        viewport.width *= 0.5f; viewport.height *= 0.5f;
        scissor.extent.width /= 2; scissor.extent.height /= 2;
        vkCmdSetViewport(_command_buffers[fi], 0, 1, &viewport);
        vkCmdSetScissor(_command_buffers[fi], 0, 1, &scissor);
      } }

    UniformBufferObject ubo = {};
    ubo.emu_height = (float)vdp2height / (float)renderHeight;
    ubo.vheight = renderHeight;
    ubo.viewport_offset = viewport.y;


    fbRender->onStartFrame(fixVdp2Regs, _command_buffers[fi]);

    int from = 0;
    int to = 0;
    bool fbRendered = false;
    bool isDestinationAlpha = (((Vdp2Regs->CCCTL >> 9) & 0x01) == 0x01);

    glm::mat4 m4(1.0f);
    glm::mat4 model = m4;
    glm::mat4 proj = glm::ortho(0.0f, (float)vdp2width, 0.0f, (float)vdp2height, 10.0f, 0.0f);
    model = glm::translate(model, glm::vec3(0.0f, 0.0f, -1.0));

    /* The VDP2 window masks, before anything reads them: the pass cleared its
       stencil plane, so they are rasterised here every field, exactly where the
       GLES renderer runs YglSetVdp2Window (after the VDP1 picture, before the
       layers).  Nothing samples a window texture any more; the layers test the
       plane in the fixed-function stage (see VdpWindowTest). */
    windowRenderer->drawMask(_command_buffers[fi], field_pass);

    // Draw Back Color 
    if (backPiepline->getQuadCount() > 0) {
      glm::mat4 MVP = model * proj;
      ubo.mvp = MVP;
      ubo.blendmode = backPiepline->blendmode;
      backPiepline->setUBO(&ubo, sizeof(ubo));
      backPiepline->updateDescriptorSets();
      vkCmdBindDescriptorSets(_command_buffers[fi], VK_PIPELINE_BIND_POINT_GRAPHICS,
        backPiepline->getPipelineLayout(), 0, 1, &backPiepline->_descriptorSet, 0, nullptr);

      vkCmdBindPipeline(_command_buffers[fi], VK_PIPELINE_BIND_POINT_GRAPHICS, backPiepline->getGraphicsPipeline());

      VkBuffer vertexBuffers[] = { vm->getVertexBuffer(backPiepline->vectexBlock) };
      VkDeviceSize offsets[] = { backPiepline->vertexOffset };

      vkCmdBindVertexBuffers(_command_buffers[fi], 0, 1, vertexBuffers, offsets);

      uint32_t quads = backPiepline->getQuadCount();
      vkCmdBindIndexBuffer(_command_buffers[fi], vm->getQuadIndexBuffer(quads),
                           0, VK_INDEX_TYPE_UINT16);

      vkCmdDrawIndexed(_command_buffers[fi], quads * 6, 1, 0, 0, 0);
    }



    for (uint32_t i = 0; i < layers.size(); i++) {

      glm::mat4 MVP = model * proj;
      ubo.mvp = MVP;
      //void* data;
      //vkMapMemory(device, _uniformBufferMemory, 0, sizeof(ubo), 0, &data);
      //memcpy(data, &ubo, sizeof(ubo));
      //vkUnmapMemory(device, _uniformBufferMemory);

      fbRendered = false;
      for (uint32_t j = 0; j < layers[i].size(); j++) {
        if (layers[i][j]->getVertexCount() > 0) {

          if (layers[i][j]->blendmode != 0 && fbRendered == false) {
            to = i;
            /* The band is only worth compositing when this field's sprites can
               reach it (the composite program discards everything outside). */
            if (!skip_fb && (Vdp1External.disptoggle & 0x01) && vdp1->hasSpritePriorityIn(from, to)) {
              if (isDestinationAlpha) {
{ if (vk_area_on()) { g_vk_area.draws += 1.0; g_vk_area.fb += (double)renderWidth * renderHeight; } fbRender->drawWithDestAlphaMode(fixVdp2Regs, _command_buffers[fi], from, to); }
              }
              else {
{ if (vk_area_on()) { g_vk_area.draws += 1.0; g_vk_area.fb += (double)renderWidth * renderHeight; } fbRender->draw(fixVdp2Regs, _command_buffers[fi], from, to); }
              }
            }
            from = to;
            fbRendered = true;
          }

          VdpPipeline * prg = layers[i][j];

          ubo.u_specialColorFunc = 0;
          ubo.specialPriority = prg->specialPriority;

          ubo.color_offset.r = prg->color_offset_val[0];
          ubo.color_offset.g = prg->color_offset_val[1];
          ubo.color_offset.b = prg->color_offset_val[2];
          ubo.color_offset.a = 0;
          ubo.blendmode = prg->blendmode;


          /* The layer's window test, expressed the way the GLES renderer does
             with glStencilFunc: which stencil pattern this layer keeps (see
             VdpWindowTest).  The window masks are in the field's stencil plane,
             so a layer with no window is drawn with the test off.  (The sprite
             window is not rasterised by this renderer yet.) */
          int layer_window_test = VDP_WINDOW_TEST_NONE;
          if (prg->bwin0 || prg->bwin1) {
            const u8 bwin1 = prg->bwin1 << 1;
            const u8 logwin1 = prg->logwin1 << 1;

            const int winmask = (prg->bwin0 | bwin1);
            int winflag = 0;
            if (prg->winmode == 0) { // and
              if (prg->bwin0) winflag = prg->logwin0;
              if (prg->bwin1) winflag |= logwin1;
            }
            else { // or
              winflag = winmask;
              if (prg->bwin0) winflag &= ~prg->logwin0;
              if (prg->bwin1) winflag &= ~logwin1;
            }
            layer_window_test = (prg->winmode == 0) ? VDP_WINDOW_TEST_ALL
                                                    : VDP_WINDOW_TEST_ANY;
            vkCmdSetStencilCompareMask(_command_buffers[fi],
                                       VK_STENCIL_FACE_FRONT_AND_BACK, (uint32_t)winmask);
            vkCmdSetStencilReference(_command_buffers[fi],
                                     VK_STENCIL_FACE_FRONT_AND_BACK, (uint32_t)winflag);
            s_win_draws++;
          }
          if (vk_area_on()) {
            if (layer_window_test != VDP_WINDOW_TEST_NONE) g_vk_area.wins += 1.0;
            if (prg->blendmode != 0) g_vk_area.blends += 1.0;
          }

          /* GLES's two-step effect (Ygl_useTmpBuffer + YglBlit*) for mosaic,
             per-line colour calculation and blur; every other layer is drawn
             straight into the field. */
          if (skip_layers) {
            /* skipped by the YAB_VK_SKIP probe */
          }
          else if (prg->effect != VdpPipeline::LAYER_EFFECT_NONE) {
            drawLayerWithEffect(_command_buffers[fi], prg, ubo, (i / 10.0f),
                                layer_window_test, isDestinationAlpha,
                                render_area, viewport, scissor);
          }

          // Normal mode
          else {

            if (prg->lineTexture != VK_NULL_HANDLE) {
              prg->setSampler(VdpPipeline::bindIdLine, prg->lineTexture, lineColor.sampler);
            }

            prg->setUBO(&ubo, sizeof(ubo));
            prg->updateDescriptorSets();
            /* TEMPORARY probe (skipL=<0..4>): drop one VDP2 layer's draws, so
               the layer program's cost can be attributed per layer. */
            if (!skip_layers && prg->probeLayer != skip_one_layer)
              bindAndDraw(_command_buffers[fi], prg, layer_window_test);
          }
        }
      }
      model = glm::translate(model, glm::vec3(0.0f, 0.0f, 0.1));

    }
    if (!skip_fb && (Vdp1External.disptoggle & 0x01) && vdp1->hasSpritePriorityIn(from, 10)) {
      if (isDestinationAlpha) {
{ if (vk_area_on()) { g_vk_area.draws += 1.0; g_vk_area.fb += (double)renderWidth * renderHeight; } fbRender->drawWithDestAlphaMode(fixVdp2Regs, _command_buffers[fi], from, 10); }
      }
      else {
{ if (vk_area_on()) { g_vk_area.draws += 1.0; g_vk_area.fb += (double)renderWidth * renderHeight; } fbRender->draw(fixVdp2Regs, _command_buffers[fi], from, 10); }
      }
    }

    if (!skip_shadow && ((fixVdp2Regs->SDCTL & 0xFF) != 0 || this->vdp1->getMsbShadowCount() != 0)) {
      fbRender->drawShadow(fixVdp2Regs, _command_buffers[fi], 0, 10);
    }

#ifndef __LIBRETRO__
    if (resolutionMode == RES_NATIVE) {
      NanovgVulkanSetDevices(device, this->getPhysicalDevice(), _renderer->getWindow()->GetVulkanRenderPass(), _command_buffers[fi]);
      OSDDisplayMessages(NULL, 0, 0);
    }
#endif

    vkCmdEndRenderPass(_command_buffers[fi]);
    VkGpuProf::mark(_command_buffers[fi], VkGpuProf::SEG_MAIN_END);

    if (resolutionMode != RES_NATIVE) {
      vkCmdBeginRenderPass(_command_buffers[fi], &render_pass_begin_info, VK_SUBPASS_CONTENTS_INLINE);
      auto c = vk::CommandBuffer(_command_buffers[fi]);
      vk::Viewport viewport;
      vk::Rect2D scissor;
      viewport.width = finalWidth;
      viewport.height = finalHeight;
      viewport.x = originx;
      viewport.y = originy;
      viewport.minDepth = 0.0f;
      viewport.maxDepth = 1.0f;
      c.setViewport(0, 1, &viewport);
      scissor.extent.width = finalWidth;
      scissor.extent.height = finalHeight;
      scissor.offset.x = originx;
      scissor.offset.y = originy;
      c.setScissor(0, 1, &scissor);
      vkCmdEndRenderPass(_command_buffers[fi]);
      blitSubRenderTarget(_command_buffers[fi]);
#ifndef __LIBRETRO__
      NanovgVulkanSetDevices(device, this->getPhysicalDevice(), _renderer->getWindow()->GetVulkanRenderPass(), _command_buffers[fi]);
      OSDDisplayMessages(NULL, 0, 0);
#endif
    }
  }

  VkGpuProf::mark(_command_buffers[fi], VkGpuProf::SEG_PRESENT_END);
  VkGpuProf::mark(_command_buffers[fi], VkGpuProf::SEG_FRAME_END);
  /* TEMPORARY probe (YAB_VK_DUMPFIELD=<field> + YAB_VK_DUMPPATH=<file>): copy
     this field's finished image out, so two builds can be compared byte for
     byte on the same field instead of through the front end's framebuffer (the
     polling granularity there is several fields, which is more than the
     content moves).  One queue wait, only on the dump field. */
  bool do_dump = false;
  VkBuffer dump_buf = VK_NULL_HANDLE;
  VkDeviceMemory dump_mem = VK_NULL_HANDLE;
  VkDeviceSize dump_size = 0;
  {
    static long dump_field = -2;
    static const char *dump_path = NULL;
    static long field_no = 0;
    if (dump_field == -2) {
      const char *f = getenv("YAB_VK_DUMPFIELD");
      dump_field = (f != NULL) ? atol(f) : -1;
      dump_path = getenv("YAB_VK_DUMPPATH");
    }
    field_no++;
    if (dump_field >= 0 && field_no == dump_field && dump_path != NULL) {
      const VkExtent2D ext = _renderer->getWindow()->GetVulkanSurfaceSize();
      dump_size = (VkDeviceSize)ext.width * (VkDeviceSize)ext.height * 4u;
      createBuffer(dump_size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                   dump_buf, dump_mem);
      if (dump_buf != VK_NULL_HANDLE) {
        do_dump = true;
        VkImage img = _renderer->getWindow()->GetVulkanActiveImage();
        VkImageMemoryBarrier to_src{};
        to_src.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        to_src.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        to_src.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        to_src.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_src.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_src.image = img;
        to_src.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        to_src.subresourceRange.levelCount = 1;
        to_src.subresourceRange.layerCount = 1;
        to_src.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        to_src.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(_command_buffers[fi], VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_src);
        VkBufferImageCopy region{};
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.layerCount = 1;
        region.imageExtent.width = ext.width;
        region.imageExtent.height = ext.height;
        region.imageExtent.depth = 1;
        vkCmdCopyImageToBuffer(_command_buffers[fi], img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               dump_buf, 1, &region);
        VkImageMemoryBarrier back = to_src;
        back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        back.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        back.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        back.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        vkCmdPipelineBarrier(_command_buffers[fi], VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &back);
        LOG_INFO("vkr: dumping field %ld to %s", field_no, dump_path);
      }
    }
  }

  vkEndCommandBuffer(_command_buffers[fi]);

#ifdef __LIBRETRO__
  /* libretro: the renderer submits the field itself, here, and signals the
     slot's completion semaphore; the front end is handed only the finished image
     plus that semaphore at the present point.  Submitting at present time
     instead (handing the command buffer over) made the front end's swap carry
     this field's whole workload and put the VDP1 and VDP2 submissions in an
     order nobody guarantees. */
  {
    vector<VkSemaphore> waitSem;
    VkSemaphore texSem = tm->getCompleteSemaphore();
    if (texSem != VK_NULL_HANDLE)
      waitSem.push_back(texSem);
    for (int i = 0; i < 2; i++) {
      VkSemaphore rbgSem = rbgGenerator->getCompleteSemaphore(i);
      if (rbgSem != VK_NULL_HANDLE)
        waitSem.push_back(rbgSem);
    }

    VkSemaphore doneSem = yabLibretroVkSlotSemaphore((unsigned)fi);
    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.waitSemaphoreCount = (uint32_t)waitSem.size();
    submit_info.pWaitSemaphores = waitSem.empty() ? nullptr : waitSem.data();
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    submit_info.pWaitDstStageMask = waitSem.empty() ? nullptr : &wait_stage;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &_command_buffers[fi];
    submit_info.signalSemaphoreCount = doneSem != VK_NULL_HANDLE ? 1u : 0u;
    submit_info.pSignalSemaphores = doneSem != VK_NULL_HANDLE ? &doneSem : nullptr;
    yabLibretroVkQueueSubmit(getVulkanQueue(), 1, &submit_info, VK_NULL_HANDLE);
  }
  yabLibretroVkFrameRecorded(_command_buffers[fi], (unsigned)fi);
  if (do_dump) {
    /* The dump field only: wait for this submission, then read the copy back. */
    yabLibretroVkDeviceWaitIdle(getDevice());
    void *p = nullptr;
    if (vkMapMemory(getDevice(), dump_mem, 0, dump_size, 0, &p) == VK_SUCCESS && p != nullptr) {
      const char *dump_path = getenv("YAB_VK_DUMPPATH");
      FILE *fp = (dump_path != NULL) ? fopen(dump_path, "wb") : NULL;
      if (fp != NULL) {
        fwrite(p, 1, (size_t)dump_size, fp);
        fclose(fp);
        LOG_INFO("vkr: dumped %llu bytes to %s", (unsigned long long)dump_size, dump_path);
      }
      vkUnmapMemory(getDevice(), dump_mem);
    }
    vkDestroyBuffer(getDevice(), dump_buf, nullptr);
    vkFreeMemory(getDevice(), dump_mem, nullptr);
  }

  VkGpuProf::cpuAdd(2, VkGpuProf::nowMs() - t2_);
  VkGpuProf::afterSubmit();
#else
  vector<VkSemaphore> waitSem;

  VkSemaphore texSem = tm->getCompleteSemaphore();
  if (texSem != VK_NULL_HANDLE) {
    waitSem.push_back(texSem);
  }

  for (int i = 0; i < 2; i++) {
    VkSemaphore rbgSem = rbgGenerator->getCompleteSemaphore(i);
    if (rbgSem != VK_NULL_HANDLE) {
      waitSem.push_back(rbgSem);
    }
  }

  // Submit command buffer
  vector<VkPipelineStageFlags> waitMasks(waitSem.size(),
      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
  VkSubmitInfo submit_info{};
  submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submit_info.waitSemaphoreCount = (uint32_t)waitSem.size();
  submit_info.pWaitSemaphores = waitSem.empty() ? nullptr : waitSem.data();
  submit_info.pWaitDstStageMask = waitMasks.empty() ? nullptr : waitMasks.data();
  submit_info.commandBufferCount = 1;
  submit_info.pCommandBuffers = &_command_buffers[fi];
  submit_info.signalSemaphoreCount = 1;
  submit_info.pSignalSemaphores = &_render_complete_semaphore;
  ErrorCheck(yabLibretroVkQueueSubmit(_renderer->GetVulkanQueue(), 1, &submit_info, VK_NULL_HANDLE));

  //vkQueueWaitIdle(getVulkanQueue());
  //vkDeviceWaitIdle(device);


#if 0
  if (resolutionMode != RES_NATIVE) {

    VkCommandBufferAllocateInfo cmdBufAllocateInfo = vks::initializers::commandBufferAllocateInfo(_command_pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1);
    VkCommandBuffer cmdBuffer;
    VK_CHECK_RESULT(vkAllocateCommandBuffers(device, &cmdBufAllocateInfo, &cmdBuffer));
    // If requested, also start recording for the new command buffer
    VkCommandBufferBeginInfo cmdBufInfo = vks::initializers::commandBufferBeginInfo();
    VK_CHECK_RESULT(vkBeginCommandBuffer(cmdBuffer, &cmdBufInfo));

    vkCmdBeginRenderPass(cmdBuffer, &render_pass_begin_info, VK_SUBPASS_CONTENTS_INLINE);
    auto c = vk::CommandBuffer(cmdBuffer);
    vk::Viewport viewport;
    vk::Rect2D scissor;
    viewport.width = finalWidth;
    viewport.height = finalHeight;
    viewport.x = originx;
    viewport.y = originy;
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    c.setViewport(0, 1, &viewport);

    scissor.extent.width = finalWidth;
    scissor.extent.height = finalHeight;
    scissor.offset.x = originx;
    scissor.offset.y = originy;
    c.setScissor(0, 1, &scissor);
    vkCmdEndRenderPass(cmdBuffer);

    blitSubRenderTarget(cmdBuffer);

    VK_CHECK_RESULT(vkEndCommandBuffer(cmdBuffer));

    VkSubmitInfo submitInfo = vks::initializers::submitInfo();
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &cmdBuffer;
    // Create fence to ensure that the command buffer has finished executing
    VkFenceCreateInfo fenceInfo = vks::initializers::fenceCreateInfo(VK_FLAGS_NONE);
    VkFence fence;
    VK_CHECK_RESULT(vkCreateFence(device, &fenceInfo, nullptr, &fence));
    // Submit to the queue
    VK_CHECK_RESULT(yabLibretroVkQueueSubmit(getVulkanQueue(), 1, &submitInfo, fence));
    // Wait for the fence to signal that command buffer has finished executing
    VK_CHECK_RESULT(vkWaitForFences(device, 1, &fence, VK_TRUE, DEFAULT_FENCE_TIMEOUT));
    vkDestroyFence(device, fence, nullptr);
    vkFreeCommandBuffers(device, _command_pool, 1, &cmdBuffer);
  }
#endif /* 0 */

  (void)submit_info;
#endif /* !__LIBRETRO__ */

  if (vk_area_on() && ++g_vk_area.fields % 60 == 0) {
    const double px = (double)renderWidth * (double)renderHeight;
    fprintf(stderr, "vkarea: n=%u draws=%.1f quads=%.0f area=%.2f screens fb=%.2f passes=%.1f effects=%.1f (%.0fx%.0f)\n",
            g_vk_area.fields, g_vk_area.draws / 60.0, g_vk_area.quads / 60.0,
            g_vk_area.area / 60.0 / px, g_vk_area.fb / 60.0 / px,
            g_vk_area.passes / 60.0, g_vk_area.effects / 60.0,
            (double)renderWidth, (double)renderHeight);
    fprintf(stderr, "vkarea2: n=%u wins=%.1f blends=%.1f vdp2=%dx%d render=%dx%d tm=%dx%d\n",
            g_vk_area.fields, g_vk_area.wins / 60.0, g_vk_area.blends / 60.0,
            vdp2width, vdp2height, (int)renderWidth, (int)renderHeight,
            tm ? (int)tm->getWidth() : 0, tm ? (int)tm->getHeight() : 0);
    g_vk_area.draws = g_vk_area.quads = g_vk_area.area = 0.0;
    g_vk_area.passes = g_vk_area.effects = 0.0;
    g_vk_area.wins = g_vk_area.blends = 0.0;
    g_vk_area.fb = 0.0;
    { fprintf(stderr, "vkdraw:");
      for (int lay_ = 0; lay_ < 8; lay_++)
        for (int i_ = 0; i_ < 256; i_++)
          if (px > 0.0 && g_vk_area.byidL[lay_][i_] > px * 0.005)
            fprintf(stderr, " L%d:%d=%.2f", lay_, i_, g_vk_area.byidL[lay_][i_] / 60.0 / px);
      fprintf(stderr, "\n");
      for (int lay_ = 0; lay_ < 8; lay_++)
        for (int i_ = 0; i_ < 256; i_++) g_vk_area.byidL[lay_][i_] = 0.0;
      for (int i_ = 0; i_ < 256; i_++) g_vk_area.byid[i_] = 0.0; }
  }

  YuiSwapBuffers();
  fbRender->onEndFrame();
  rbgGenerator->onFinish();
  frameCount++;

}



void VIDVulkan::readVdp2ColorOffset(Vdp2 * regs, vdp2draw_struct *info, int mask)
{
  if (regs->CLOFEN & mask)
  {
    // color offset enable
    if (regs->CLOFSL & mask)
    {
      // color offset B
      info->cor = regs->COBR & 0xFF;
      if (regs->COBR & 0x100)
        info->cor |= 0xFFFFFF00;

      info->cog = regs->COBG & 0xFF;
      if (regs->COBG & 0x100)
        info->cog |= 0xFFFFFF00;

      info->cob = regs->COBB & 0xFF;
      if (regs->COBB & 0x100)
        info->cob |= 0xFFFFFF00;
    }
    else
    {
      // color offset A
      info->cor = regs->COAR & 0xFF;
      if (regs->COAR & 0x100)
        info->cor |= 0xFFFFFF00;

      info->cog = regs->COAG & 0xFF;
      if (regs->COAG & 0x100)
        info->cog |= 0xFFFFFF00;

      info->cob = regs->COAB & 0xFF;
      if (regs->COAB & 0x100)
        info->cob |= 0xFFFFFF00;
    }
  }
  else { // color offset disable
    info->cor = 0;
    info->cob = 0;
    info->cog = 0;

  }
}

#define Y_MAX(a, b) ((a) > (b) ? (a) : (b))

void VIDVulkan::updateBackColor() {

  u32 scrAddr;
  int dot;
  vdp2draw_struct info;

  static unsigned char lineColors[512 * 3];
  static int line[512 * 4];

  if (fixVdp2Regs->VRSIZE & 0x8000)
    scrAddr = (((fixVdp2Regs->BKTAU & 0x7) << 16) | fixVdp2Regs->BKTAL) * 2;
  else
    scrAddr = (((fixVdp2Regs->BKTAU & 0x3) << 16) | fixVdp2Regs->BKTAL) * 2;

  readVdp2ColorOffset(fixVdp2Regs, &info, 0x20);
  dot = T1ReadWord(Vdp2RamRender, scrAddr);
  u32* back_pixel_data = backColor.dynamicBuf;
  int lineCount = 1;
  if ((fixVdp2Regs->BKTAU & 0x8000) != 0) {
    lineCount = vdp2height;
  }

  for (int i = 0; i < lineCount; i++) {
    u8 r, g, b, a;
    /* Double-density interlace: the background colour table has one entry per
       field line, which the two screen lines of that field share. The address
       also wraps inside the 512 KB of VDP2 VRAM, as in the GLES path. */
    dot = T1ReadWord(Vdp2RamRender, (scrAddr + 2 * (_vdp2_interlace ? (i >> 1) : i)) & 0x7FFFF);
    r = Y_MAX(((dot & 0x1F) << 3) + info.cor, 0);
    g = Y_MAX((((dot & 0x3E0) >> 5) << 3) + info.cog, 0);
    b = Y_MAX((((dot & 0x7C00) >> 10) << 3) + info.cob, 0);
    if (fixVdp2Regs->CCCTL & 0x2) {
      a = 0xFF;
    }
    else {
      a = ((~fixVdp2Regs->CCRLB & 0x1F00) >> 5) + 0x7;
    }
    *back_pixel_data++ = (a << 24) | ((b & 0xFF) << 16) | ((g & 0xFF) << 8) | (r & 0xFF);
  }
  /* TEMPORARY probe (skipback): drop the back screen's quad. */
  if (!yab_probe_flag("skipback")) genPolygonBack();
}


void VIDVulkan::updateLineColor(void) {
  u32 cacheaddr = 0xFFFFFFFF;
  int inc = 0;
  int line_cnt = vdp2height;
  int i = 0;
  u32 * line_pixel_data = NULL;
  u32 addr = 0;

  if (fixVdp2Regs->LNCLEN == 0) return;

  line_pixel_data = lineColor.dynamicBuf;
  if (line_pixel_data == NULL) {
    return;
  }

  if ((fixVdp2Regs->LCTA.part.U & 0x8000)) {
    inc = 0x02; // single color
  }
  else {
    inc = 0x00; // color per line
  }

  u8 alpha = 0xFF;
  // Color calculation ratio mode Destination Alpha
  // Use blend value CRLB
  if ((fixVdp2Regs->CCCTL & 0x0300) == 0x0200) {
    alpha = (float)(fixVdp2Regs->CCRLB & 0x1F) / 32.0f * 255.0f;
  }

  addr = (fixVdp2Regs->LCTA.all & 0x7FFFF) * 0x2;
  for (i = 0; i < line_cnt; i++) {
    u16 LineColorRamAdress = T1ReadWord(Vdp2RamRender, addr & 0x7FFFF);
    *(line_pixel_data) = Vdp2ColorRamGetColor(LineColorRamAdress, alpha);
    line_pixel_data++;
    /* Double-density interlace: one table entry per field line, shared by the two
       screen lines of that field; the address wraps inside VDP2 VRAM. */
    if (!_vdp2_interlace || (i & 1)) addr += inc;
  }

}


void VIDVulkan::Vdp2DrawScreens(void)
{
  u32 scrAddr;
  int dot;
  vdp2draw_struct info;

#if 0
  readVdp2ColorOffset(fixVdp2Regs, &info, 0x20);

  if (fixVdp2Regs->VRSIZE & 0x8000)
    scrAddr = (((fixVdp2Regs->BKTAU & 0x7) << 16) | fixVdp2Regs->BKTAL) * 2;
  else
    scrAddr = (((fixVdp2Regs->BKTAU & 0x3) << 16) | fixVdp2Regs->BKTAL) * 2;

  dot = T1ReadWord(Vdp2RamRender, scrAddr);
  setClearColor(
    (float)(((dot & 0x1F) << 3) + info.cor) / (float)(0xFF),
    (float)((((dot & 0x3E0) >> 5) << 3) + info.cog) / (float)(0xFF),
    (float)((((dot & 0x7C00) >> 10) << 3) + info.cob) / (float)(0xFF));
#endif

  /* TEMPORARY probe (YAB_BLOCK_PROBE=1): where the VDP2 layer build spends its
     CPU, and whether its wall time is work or a wait. */
  static int vb_on = -1;
  static double vb_wall, vb_cpu, vb_seg[6]; static unsigned vb_n;
  static double vb_m[7];
  if (vb_on < 0) {
#ifdef YAB_CPU_SPLIT
    vb_on = 1;   /* build-time form: an Android app cannot set the environment */
#else
    const char *e = getenv("YAB_BLOCK_PROBE"); vb_on = (e != NULL && e[0] != 0 && e[0] != '0');
#endif
  }
  struct timespec w0_, c0_;
  if (vb_on) {
    clock_gettime(CLOCK_MONOTONIC, &w0_); clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c0_);
    vb_m[0] = w0_.tv_sec * 1e3 + w0_.tv_nsec / 1e6;
  }
#define VB_MARK(i) do { if (vb_on) { struct timespec t_; clock_gettime(CLOCK_MONOTONIC, &t_); \
    vb_m[i] = t_.tv_sec * 1e3 + t_.tv_nsec / 1e6; } } while (0)

  layers.clear();
  layers.resize(10);
  windowRenderer->generateWindowInfo(fixVdp2Regs, 0);
  windowRenderer->generateWindowInfo(fixVdp2Regs, 1);
  updateLineColor();
  updateBackColor();
  VB_MARK(1);
  drawNBG3();
  VB_MARK(2);
  drawNBG2();
  VB_MARK(3);
  drawNBG1();
  VB_MARK(4);
  drawNBG0();
  VB_MARK(5);
  drawRBG0();
  VB_MARK(6);
#undef VB_MARK

  if (vb_on) {
    struct timespec w1_, c1_;
    clock_gettime(CLOCK_MONOTONIC, &w1_); clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c1_);
    vb_wall += (w1_.tv_sec - w0_.tv_sec) * 1e3 + (w1_.tv_nsec - w0_.tv_nsec) / 1e6;
    vb_cpu  += (c1_.tv_sec - c0_.tv_sec) * 1e3 + (c1_.tv_nsec - c0_.tv_nsec) / 1e6;
    for (int i_ = 0; i_ < 6; i_++) vb_seg[i_] += vb_m[i_ + 1] - vb_m[i_];
    if (++vb_n % 60 == 0) {
      LOG_INFO("vkscreens: n=%u wall=%.2f cpu=%.2f | pre=%.2f nbg3=%.2f nbg2=%.2f nbg1=%.2f nbg0=%.2f rbg0=%.2f",
              vb_n, vb_wall / 60.0, vb_cpu / 60.0,
              vb_seg[0] / 60.0, vb_seg[1] / 60.0, vb_seg[2] / 60.0, vb_seg[3] / 60.0,
              vb_seg[4] / 60.0, vb_seg[5] / 60.0);
      LOG_INFO("vksplit: map=%.2f(%u) mapline=%.2f(%u) bmpscroll=%.2f(%u) bmpzoom=%.2f(%u) rotate=%.2f(%u)",
              g_vk_split.ms[0] / 60.0, g_vk_split.n[0] / 60,
              g_vk_split.ms[1] / 60.0, g_vk_split.n[1] / 60,
              g_vk_split.ms[2] / 60.0, g_vk_split.n[2] / 60,
              g_vk_split.ms[3] / 60.0, g_vk_split.n[3] / 60,
              g_vk_split.ms[4] / 60.0, g_vk_split.n[4] / 60);
      g_vk_split.reset();
      if (gp_probe_on()) {
        LOG_INFO("vkpline: word_lines=%.0f pixel_lines=%.0f mid_lines=%.0f pixel_px=%.0f | colornum=%d ptw=%d cellw=%d ca&7=%d spmode=%d lscroll=%d",
                 (double)g_pl_word_lines / 60.0, (double)g_pl_pixel_lines / 60.0,
                 (double)g_pl_mid_lines / 60.0, (double)g_pl_pixel_px / 60.0,
                 g_pl_mode[0], g_pl_mode[1], g_pl_mode[2],
                 g_pl_mode[3], g_pl_mode[4], g_pl_mode[5]);
        g_pl_word_lines = g_pl_pixel_lines = g_pl_pixel_px = g_pl_mid_lines = 0;
        LOG_INFO("vkgp: calls=%.0f sel=%.2f rest=%.2f switches=%.1f (ms/field)",
                 (double)g_gp_calls / 60.0, g_gp_ms[0] / 60.0, g_gp_ms[1] / 60.0,
                 (double)g_gp_switches / 60.0);
        g_gp_ms[0] = g_gp_ms[1] = 0.0;
        g_gp_calls = g_gp_switches = 0;
      }
      vb_wall = vb_cpu = 0.0;
      for (int i_ = 0; i_ < 6; i_++) vb_seg[i_] = 0.0;
    }
  }
}

#ifdef __LIBRETRO__
/* The port defines this hook in libretro.c with C linkage.  A block-scope
   `extern` inside a C++ function gets the C++ mangled name, so the weak
   reference never resolved and the Vulkan renderer never told the front end
   about a mode change.  The weak attribute keeps the standalone linkable. */
extern "C" void Vdp2ModeChanged(int w, int h) __attribute__((weak));
#endif

void VIDVulkan::Vdp2SetResolution(u16 TVMD)
{
  int width = 0, height = 0;
  int wratio = 1, hratio = 1;

  // Horizontal Resolution
  switch (TVMD & 0x7)
  {
  case 0:
    width = 320;
    wratio = 1;
    break;
  case 1:
    width = 352;
    wratio = 1;
    break;
  case 2:
    width = 640;
    wratio = 2;
    break;
  case 3:
    width = 704;
    wratio = 2;
    break;
  case 4:
    width = 320;
    wratio = 1;
    break;
  case 5:
    width = 352;
    wratio = 1;
    break;
  case 6:
    width = 640;
    wratio = 2;
    break;
  case 7:
    width = 704;
    wratio = 2;
    break;
  }

  // Vertical Resolution
  switch ((TVMD >> 4) & 0x3)
  {
  case 0:
    height = 224;
    break;
  case 1: height = 240;
    break;
  case 2: height = 256;
    break;
  default:
    /* Bits 4-5 have four values but only three are assigned. A fixed 256 is what
       the GLES path uses: a height of 0 would build a framebuffer with no rows (an
       incomplete attachment), and reading back vdp2height would be doubled again
       by the double-density interlace case below. */
    height = 256;
    break;
  }

  hratio = 1;
  _mode_known = true;

  // Check for interlace
  switch ((TVMD >> 6) & 0x3)
  {
  case 3: // Double-density Interlace
    height *= 2;
    hratio = 2;
    _vdp2_interlace = 1;
    break;
  case 2: // Single-density Interlace
  case 0: // Non-interlace
  default:
    _vdp2_interlace = 0;
    break;
  }

  SetSaturnResolution(width, height);
#ifdef __LIBRETRO__
  /* Same hook the GL core fires at this point (vidogl.c: Vdp2SetResolution):
     the port records this field's mode, publishes it with SET_GEOMETRY and
     reconfigures the renderer's targets.  The weak symbol keeps the standalone
     linkable -- only the libretro build defines it. */
  if (Vdp2ModeChanged)
    Vdp2ModeChanged(width, height);
#endif
  /* VDP1 double interlace: FBCR bit 3 enables it and bit 2 selects the field.
     The bitmap background path (drawBitmapCoordinateInc) then draws every second
     line of that field.  Read from the same source as the GLES path
     (Vdp1SetTextureRatio): the render-time snapshot of the registers, so a mid
     frame write cannot move the geometry. */
  {
    const u16 fbcr = Vdp1RenderRegsValid ? Vdp1RenderFBCR : Vdp1Regs->FBCR;
    vdp1_interlace = (fbcr & 0x8) ? ((fbcr & 0x4) ? 2 : 1) : 0;
  }
  vdp1->setTextureRatio(wratio, hratio);
}

void VIDVulkan::GetGlSize(int * width, int * height)
{
  *width = this->renderWidth;
  *height = this->renderHeight;
}

void VIDVulkan::Vdp1ReadFrameBuffer(u32 type, u32 addr, void * out)
{
  this->vdp1->readFrameBuffer(type, addr, out);
}

void VIDVulkan::SetFilterMode(int type)
{
}

void VIDVulkan::Sync()
{
#ifdef __LIBRETRO__
  /* Field boundary.  Both texture managers record this field's uploads into one
     command buffer and remap their staging buffers straight after submitting it
     (TextureManager::updateTextureImage), so by the time the engine calls Sync()
     -- after present, before the next field touches those buffers -- the GPU
     must have executed those copies.  Without this wait the next field's CPU
     writes race the pending copies and the command buffer is re-begun while
     still pending (the validation layer reports both as VUID violations).

     This is the same rule the GLES path keeps in VIDOGLSync(): it waits for its
     atlas upload fence before the atlas may be mapped again.  It waits that one
     submission only -- not the frame, which under a libretro front end is the
     front end's to submit and fence. */
  { const double t_ = VkGpuProf::nowMs();
    if (vdp1 != nullptr) vdp1->waitUploads();
    if (tm != nullptr) tm->waitUploads();
    VkGpuProf::cpuAdd(3, VkGpuProf::nowMs() - t_); }

  /* TEMPORARY probe (YAB_VK_DRAIN=1): after the upload fences, how much GPU work
     is still queued for this field?  An empty submit with a fence waits for the
     rest of the queue.  It serialises the pipeline, so it measures, not optimises. */
  { static int on_ = -1; static double acc_; static unsigned n_;
    static VkCommandBuffer cb_ = VK_NULL_HANDLE; static VkFence fe_ = VK_NULL_HANDLE;
    if (on_ < 0) { const char *e = getenv("YAB_VK_DRAIN"); on_ = (e != NULL && e[0] == '1'); }
    if (on_) {
      const double t0_ = VkGpuProf::nowMs();
      const VkDevice device = _renderer->GetVulkanDevice();
      if (cb_ == VK_NULL_HANDLE) {
        VkCommandBufferAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        ai.commandPool = _command_pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        vkAllocateCommandBuffers(device, &ai, &cb_);
        VkFenceCreateInfo fi{};
        fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        vkCreateFence(device, &fi, nullptr, &fe_);
      }
      VkCommandBufferBeginInfo bi{};
      bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      vkResetCommandBuffer(cb_, 0);
      vkBeginCommandBuffer(cb_, &bi);
      vkEndCommandBuffer(cb_);
      VkSubmitInfo si{};
      si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      si.commandBufferCount = 1;
      si.pCommandBuffers = &cb_;
      yabLibretroVkQueueSubmit(getVulkanQueue(), 1, &si, fe_);
      vkWaitForFences(device, 1, &fe_, VK_TRUE, UINT64_MAX);
      vkResetFences(device, 1, &fe_);
      acc_ += VkGpuProf::nowMs() - t0_;
      if (++n_ % 60 == 0) {
        fprintf(stderr, "vkdrain: n=%u drain_ms=%.2f\n", n_, acc_ / 60.0);
        acc_ = 0.0;
      }
    }
  }

#endif
}

void VIDVulkan::Vdp1WriteFrameBuffer(u32 type, u32 addr, u32 val)
{
  this->vdp1->writeFrameBuffer(type, addr, val);
}

void VIDVulkan::Vdp1EraseWrite(void)
{
  vdp1->erase();
}

void VIDVulkan::Vdp1FrameChange(void)
{
  vdp1->change();
}

void VIDVulkan::SetSettingValue(int type, int value)
{

  switch (type) {
  case VDP_SETTING_FILTERMODE:
    //_Ygl->aamode = value; ToDo
    break;
  case VDP_SETTING_RESOLUTION_MODE:
#ifdef __LIBRETRO__
    /* libretro: "original" (RES_ORIGINAL) used to render the scene into an
       intermediate target and blit it into the front end's image every field.
       The front end's image is already at the display size, so render the scene
       straight into it (RES_NATIVE), which removes that target and the blit.
       2x/4x keep the intermediate target: they are supersampling modes and
       need a target larger than the front end's image. */
    if (value == RES_ORIGINAL) value = RES_NATIVE;
#endif
    if (resolutionMode != value) {
      resolutionMode = value;
      rebuildFrameBuffer = 1; // rebuild frame buffers at the top of frame
    }
    break;
  case VDP_SETTING_RBG_RESOLUTION_MODE:
    rbgResolutionMode = value;
    break;

  case VDP_SETTING_RBG_USE_COMPUTESHADER:
    /* Force use compute Shader
        _Ygl->rbg_use_compute_shader = value;
        if (_Ygl->rbg_use_compute_shader) {
          g_rgb0.async = 0;
        }
        else {
          g_rgb0.async = 1;
        }
    */
    break;
  case VDP_SETTING_POLYGON_MODE:
      if (polygonMode != value) {
        if (!this->_renderer->isTessellationAvailable() && value == GPU_TESSERATION) {
          polygonMode = PERSPECTIVE_CORRECTION;
          YuiErrorMsg("This device does not support GPU Tesseration." );
          return;
        }
        rebuildPipelines = 1; // rebuild frame buffers at the top of frame
      }
      polygonMode = (POLYGONMODE)value;
    break;
    //case VDP_SETTING_ROTATE_SCREEN:
      //_Ygl->rotate_screen = value;
    //  break;
  }
}

void VIDVulkan::GetNativeResolution(int * width, int * height, int * interlace)
{
  /* The port polls this once per field to decide whether the front end's
     geometry has to change (it is the GL core's contract, see
     VIDOGLGetNativeResolution).  It used to be an empty stub, so a mode change
     never reached either the front end or VIDVulkan::resize(). */
  if (!_mode_known) {
     /* Nothing has been drawn yet; the GL core reports the same (its vdp2width
        starts at 0), and the port then keeps its base geometry for this field. */
     if (width != NULL) *width = 0;
     if (height != NULL) *height = 0;
     if (interlace != NULL) *interlace = 0;
     return;
  }
  if (width != NULL) *width = vdp2width;
  if (height != NULL) *height = vdp2height;
  if (interlace != NULL) *interlace = _vdp2_interlace;
}

void VIDVulkan::Vdp2DispOff(void)
{
}

void VIDVulkan::setClearColor(float r, float g, float b)
{
  _clear_r = r;
  _clear_g = g;
  _clear_b = b;
}

void VIDVulkan::SetSaturnResolution(int width, int height) {

  //YglChangeResolution(width, height); ToDo
  //YglSetDensity((vdp2_interlace == 0) ? 1 : 2); ToDo


  if (vdp2width != width || vdp2height != height) {

    int deviceWidth = _renderer->getWindow()->GetVulkanSurfaceSize().width;
    int deviceHeight = _renderer->getWindow()->GetVulkanSurfaceSize().height;
    renderHeight = deviceHeight;
    renderWidth = deviceWidth;

    vdp2width = width;
    vdp2height = height;
    if (deviceWidth != 0 && deviceHeight != 0) {
      originx = 0;
      originy = 0;

#ifdef __LIBRETRO__
      /* libretro: the front end owns the aspect ratio and the scaling, the core
         only reports the frame size (SET_GEOMETRY).  The standalone's centring
         math below must never run here: it derives originx from the device and
         VDP2 sizes, and for some mode combinations that value is negative, which
         Vulkan rejects (vkCmdSetScissor / vkCmdBlitImage), and the driver then
         drops the device. */
      const int use_aspect = 0;
#else
      const int use_aspect = (aspect_rate_mode != FULL);
#endif
      if (use_aspect) {

        float hrate;
        float wrate;
        switch (aspect_rate_mode) {
        case ORIGINAL:
          hrate = (float)((vdp2height > 256) ? vdp2height / 2 : vdp2height) / (float)((vdp2width > 352) ? vdp2width / 2 : vdp2width);
          wrate = (float)((vdp2width > 352) ? vdp2width / 2 : vdp2width) / (float)((vdp2height > 256) ? vdp2height / 2 : vdp2height);
          break;
        case _4_3:
          hrate = 3.0 / 4.0;
          wrate = 4.0 / 3.0;
          break;
        case _16_9:
          hrate = 9.0 / 16.0;
          wrate = 16.0 / 9.0;
          break;
        }

        if (rotate_screen) {
          if (isFullScreen) {
            if (deviceWidth > deviceHeight) {
              originy = deviceHeight - (deviceHeight - deviceWidth * wrate);
              renderHeight = deviceWidth * wrate;
              renderWidth = deviceWidth;
            }
            else {
              originx = (deviceWidth - deviceHeight * hrate) / 2.0f;
              renderWidth = deviceHeight * hrate;
              renderHeight = deviceHeight;
            }
          }
          else {
            originx = (deviceWidth - deviceHeight * hrate) / 2.0f;
            renderWidth = deviceHeight * hrate;
            renderHeight = deviceHeight;
          }
        }
        else {
          if (isFullScreen) {
            if (deviceHeight > deviceWidth) {
              originy = 0; // deviceWidth * hrate; // deviceHeight; // -(deviceHeight - deviceWidth * hrate);
              renderHeight = deviceWidth * hrate;
              renderWidth = deviceWidth;
            }
            else {
              originx = (deviceWidth - deviceHeight * wrate) / 2.0f;
              renderWidth = deviceHeight * wrate;
              renderHeight = deviceHeight;
            }
          }
          else {

            if (deviceHeight > deviceWidth) {
              originy = (deviceHeight - deviceWidth * hrate) / 2.0f;
              renderHeight = deviceWidth * hrate;
              renderWidth = deviceWidth;
            }
            else {
              originx = (deviceWidth - deviceHeight * wrate) / 2.0f;
              renderWidth = deviceHeight * wrate;
              renderHeight = deviceHeight;
              if (originx < 0) {
                originx = 0;
                originy = (deviceHeight - deviceWidth * hrate) / 2.0f;
                renderHeight = deviceWidth * hrate;
                renderWidth = deviceWidth;
              }
            }
          }
        }
      }
    }

    finalWidth = renderWidth;
    finalHeight = renderHeight;

    switch (resolutionMode) {
    case RES_NATIVE:
      //renderWidth = GlWidth;
      //renderHeight = GlHeight;
      rebuildFrameBuffer = 1;
      break;
    case RES_4x:
      renderWidth = vdp2width * 4;
      renderHeight = vdp2height * 4;
      rebuildFrameBuffer = 1;
      break;
    case RES_2x:
      renderWidth = vdp2width * 2;
      renderHeight = vdp2height * 2;
      rebuildFrameBuffer = 1;
      break;
    case RES_ORIGINAL:
      renderWidth = vdp2width;
      renderHeight = vdp2height;
      rebuildFrameBuffer = 1;
      break;
    case RES_720P:
      renderWidth = 1280;
      renderHeight = 720;
      rebuildFrameBuffer = 1;
      break;
    case RES_1080P:
      renderWidth = 1920;
      renderHeight = 1080;
      rebuildFrameBuffer = 1;
      break;
    }
  }

}

// VdpPipeline ** pipleLine out �������ꂽ�p�C�v���C���I�u�W�F�N�g
// vdp2draw_struct * input  in �����p�����[�^
// CharTexture * output out �������ꂽ�e�N�X�`����� NULL�̏ꍇ,�L���b�V�����W���g��
// float * colors ���_���Ƃ̐F VDP2�ł͎g��Ȃ�
// TextureCache * c �L���b�V�����W
// int cash_flg 1�̏ꍇ c�̃L���b�V�����W���X�V����
/* Port of YglQuadSlot (ygles.c): full-frame content that is rewritten every field
   (bitmaps with zoom/line scroll, the per-line raster) gets a fixed atlas position
   instead of a new one each field, so it does not push the whole atlas into a
   flush and take the cached tiles with it. The caller always rasters again; on a
   hit *texture is rebuilt to point at the stored position. */
/* One key per call site, same scheme as YglQuadSlot's (ygles.c). */
#define SLOT_KEY_BASE 0xC0000000CADull
#define SLOT_KEY(site) (SLOT_KEY_BASE ^ ((uint64_t)((site) + 1) << 44))
#define SLOT_KEY_NBG0_ZOOM    SLOT_KEY(1)
#define SLOT_KEY_NBG0_LINE    SLOT_KEY(2)
#define SLOT_KEY_NBG0_PERLINE SLOT_KEY(3)
#define SLOT_KEY_NBG1_ZOOM    SLOT_KEY(4)
#define SLOT_KEY_NBG1_LINE    SLOT_KEY(5)
#define SLOT_KEY_NBG1_PERLINE SLOT_KEY(6)
#define SLOT_KEY_NBG2         SLOT_KEY(7)
#define SLOT_KEY_NBG3         SLOT_KEY(8)

/* ---- Per-line raster skip (port of the GLES fast path) ---------------------
   The GLES renderer skips the per-line background raster when nothing that the
   last raster read has changed (ygles.c YglQuadSlot + vidogl.c OnewayQuad).
   The fixed slot keeps its content, the quad is still emitted from it, but the
   CPU raster, the dirty rect and the upload are dropped.  Ported here for the
   same two sites, NBG0 and NBG1 per-line (3 and 6).

   What the cached content depends on: the draw struct, the VDP2 registers the
   raster reads, the line-scroll table, the colour RAM (when the special colour
   mode resolves colours on the CPU) and the atlas geometry, all folded into one
   signature; and the VRAM pages the raster actually read, compared by content
   (FNV over each 4 KB page) so that rewriting the same data does not count as a
   change.  The pages are re-hashed only when v2_page_seq says they were written.
   The raster reads the per-field snapshot (Vdp2RamRender), like the OpenGL raster: the
   render thread runs while the emulation thread writes the next field's data into the live
   Vdp2Ram.  The page hashes here stay on the live buffer, the one the v2_page_seq stamps
   below come from; hashing the snapshot made the change land one dispatch late and the
   decathlt mosaic test then drew an outdated atlas slot (146 of 204 fields differed). */
#define VK_RS_MARK(a) do { const u32 rp_ = ((u32)(a) & 0x7FFFF) >> 12; s_vk_rs_mask[rp_ >> 6] |= 1ULL << (rp_ & 63); } while (0)

static int s_vk_rs_mask_on = 0;
static u64 s_vk_rs_mask[2];
static unsigned int s_vk_rs_frame = 1;
static unsigned int s_vk_rs_last[8];
static void VkRsField(void) { s_vk_rs_frame++; }
static struct {
  int valid;
  u64 sig;
  unsigned int skips;
  u64 mask[2];
  u64 gh;          /* hash of the pages read by the last raster */
} s_vk_rs[8];

static u64 VkRsFnv(const void *p, size_t n, u64 f) {
  const unsigned char *b = (const unsigned char *)p;
  size_t i;
  for (i = 0; i < n; i++) { f ^= b[i]; f *= 1099511628211ULL; }
  return f;
}

static u32 s_vk_rs_pseq[128];
static u64 s_vk_rs_phash[128];
static u32 s_vk_rs_pgen[128];
static int s_vk_rs_pinit = 0;

/* Re-hash the pages whose stamp changed since the last call.  A page whose
   content hash did not change does not bump its generation, so a game that
   rewrites the same tile data leaves the signature alone. */
static void VkRsPages(void) {
  int p;
  for (p = 0; p < 128; p++) {
    const u32 q = v2_page_seq[p];
    if (!s_vk_rs_pinit || q != s_vk_rs_pseq[p]) {
      const u64 hh = VkRsFnv(Vdp2Ram + (p << 12), 4096, 1469598103934665603ULL);
      s_vk_rs_pseq[p] = q;
      if (!s_vk_rs_pinit || hh != s_vk_rs_phash[p]) { s_vk_rs_phash[p] = hh; s_vk_rs_pgen[p]++; }
    }
  }
  s_vk_rs_pinit = 1;
}

static u64 VkRsGenHash(const u64 *m) {
  u64 f = 1469598103934665603ULL;
  int p;
  for (p = 0; p < 128; p++) if (m[p >> 6] & (1ULL << (p & 63))) {
    f = VkRsFnv(&p, sizeof(p), f);
    f = VkRsFnv(&s_vk_rs_pgen[p], 4, f);
  }
  return f;
}

/* Inputs of the per-line raster other than the VRAM content.  The field list is
   the GLES one (vidogl.c, RsSig) minus the values only the GLES path reads
   (vdp1_interlace, the GL atlas generation); the atlas geometry is included
   instead so a reallocation forces one fresh raster, and the interlace half
   option is now a raster input on this side too. */
static u64 VkRsSig(const vdp2draw_struct *it, int v2w, int v2h,
                   unsigned int atlas_w, unsigned int atlas_h) {
  u64 f = 1469598103934665603ULL;
#define VK_RSF(x) f = VkRsFnv(&it->x, sizeof(it->x), f)
  VK_RSF(flipfunction); VK_RSF(supplementdata); VK_RSF(cellw); VK_RSF(cellh);
  VK_RSF(pagewh); VK_RSF(patternwh); VK_RSF(colornumber); VK_RSF(coordincx);
  VK_RSF(transparencyenable); VK_RSF(specialcolormode); VK_RSF(planew); VK_RSF(planeh);
  VK_RSF(islinescroll); VK_RSF(coloroffset); VK_RSF(specialcode); VK_RSF(sv); VK_RSF(sh);
  VK_RSF(lineinc); VK_RSF(coordincy); VK_RSF(alpha); VK_RSF(char_bank);
  VK_RSF(specialprimode); VK_RSF(bEnWin0); VK_RSF(bEnWin1); VK_RSF(priority);
  VK_RSF(patterndatasize); VK_RSF(mapwh); VK_RSF(auxmode); VK_RSF(PlaneAddr);
  VK_RSF(maxzoom); VK_RSF(isverticalscroll); VK_RSF(id); VK_RSF(cor); VK_RSF(cog);
  VK_RSF(cob); VK_RSF(WindowArea0); VK_RSF(WindowArea1); VK_RSF(mosaicymask);
  VK_RSF(mosaicxmask); VK_RSF(linescreen); VK_RSF(lineTexture); VK_RSF(blendmode);
  VK_RSF(bEnSpriteWin); VK_RSF(WindowAreaSprite); VK_RSF(LogicWin);
  VK_RSF(linescrolltbl); VK_RSF(isbitmap);
  if (it->isverticalscroll) { VK_RSF(verticalscrolltbl); VK_RSF(verticalscrollinc); }
#undef VK_RSF
#define VK_RSR(x) f = VkRsFnv(&fixVdp2Regs->x, sizeof(fixVdp2Regs->x), f)
  VK_RSR(CHCTLA); VK_RSR(CHCTLB); VK_RSR(BMPNA); VK_RSR(BMPNB); VK_RSR(MPOFN);
  VK_RSR(PLSZ); VK_RSR(SCRCTL); VK_RSR(ZMCTL); VK_RSR(PRINA); VK_RSR(PRINB);
  VK_RSR(SFPRMD); VK_RSR(SFCCMD); VK_RSR(CRAOFA); VK_RSR(BGON); VK_RSR(CCCTL);
  VK_RSR(SFSEL); VK_RSR(SFCODE); VK_RSR(PNCN0); VK_RSR(PNCN1); VK_RSR(MPABN0);
  VK_RSR(MPCDN0); VK_RSR(MPABN1); VK_RSR(MPCDN1); VK_RSR(RAMCTL);
  VK_RSR(VCSTA.all); VK_RSR(LSTA0.all); VK_RSR(LSTA1.all); VK_RSR(VRSIZE);
#undef VK_RSR
  if (it->specialcolormode == 3) f = VkRsFnv(Vdp2ColorRam, 0x1000, f);
  if (it->lineinfo && it->islinescroll && it->lineinc) {
    const int linemask = (it->lineinc == 2) ? 1 : (it->lineinc == 4) ? 3 : (it->lineinc == 8) ? 7 : 0;
    int n = v2h / (linemask + 1) + 1;
    if (n > 512) n = 512;
    f = VkRsFnv(it->lineinfo, (size_t)n * sizeof(vdp2Lineinfo), f);
  }
  {
    u32 live[5];
    live[0] = Vdp2Regs->VRSIZE; live[1] = fixVdp2Regs->CCCTL;
    live[2] = (u32)Vdp2Internal.ColorMode; live[3] = v2_flush_seq;
    live[4] = (u32)InterlaceHalfActive();
    f = VkRsFnv(live, sizeof(live), f);
  }
  f = VkRsFnv(&v2w, sizeof(v2w), f);
  f = VkRsFnv(&v2h, sizeof(v2h), f);
  f = VkRsFnv(&atlas_w, sizeof(atlas_w), f);
  f = VkRsFnv(&atlas_h, sizeof(atlas_h), f);
  return f;
}

static void VkRsBefore(void) { s_vk_rs_mask[0] = s_vk_rs_mask[1] = 0; s_vk_rs_mask_on = 1; }

static void VkRsAfter(int site, const vdp2draw_struct *info) {
  s_vk_rs_mask_on = 0;
  /* the vertical scroll table is read once per cell, outside getPalAndCharAddr */
  if (info->isverticalscroll) { VK_RS_MARK(info->verticalscrolltbl); VK_RS_MARK(info->verticalscrolltbl + 3); }
  s_vk_rs[site].mask[0] = s_vk_rs_mask[0];
  s_vk_rs[site].mask[1] = s_vk_rs_mask[1];
  s_vk_rs[site].gh = VkRsGenHash(s_vk_rs_mask);
}

/* Returns 1 when the caller has to raster into *texture, 0 when the stored slot
   content is still valid and only the quad had to be emitted (quad_only, see
   genSlotPerLine). */
int VIDVulkan::genSlotPolygon(VdpPipeline ** pipleLine, vdp2draw_struct * input, CharTexture * texture, uint64_t key, int quad_only) {
  TextureCache c;
  unsigned int sx = 0, sy = 0;
  /* A slot texture already holds the whole layer as it is displayed: the raster
     sampled it through the layer's coordinate increment (the vertical and
     horizontal zoom, and the per-line zoom of a line scroll layer).  The quad
     therefore covers the layer rectangle 1:1, exactly like the GLES slot path,
     which emits YglQuad_in()'s raw vertices.  genPolygon() applies the coordinate
     increment for tiles, where every cell is its own quad; applying it to the
     full-layer quad as well scales the layer a second time.  A double-density
     interlaced line scroll background sets the vertical zoom to an increment of 2
     (ZMYN = 0x8000), and with the double application it was drawn twice as high,
     its bottom half pushed off the screen. */
  vdp2draw_struct quad = *input;
  quad.coordincx = 1.0f;
  quad.coordincy = 1.0f;
  quad.cx = 0;
  quad.cy = 0;
  const int slot = tm->slotLookup(key, (unsigned int)input->cellw, (unsigned int)input->cellh, &sx, &sy,
                                  quad_only ? 0 : 1);
  if (slot == 1) {
    c.x = (float)sx;
    c.y = (float)sy;
    genPolygon(pipleLine, &quad, NULL, NULL, &c, 0);
    if (quad_only) {
      /* content unchanged: the quad was emitted from the stored position; no
         raster, no dirty rows, no upload */
      texture->textdata = NULL;
      texture->w = 0;
      return 0;
    }
    texture->w = (int)tm->getWidth() - (int)input->cellw;
    texture->textdata = (uint32_t *)tm->data() + (size_t)sy * tm->getWidth() + sx;
    return 1;
  }
  if (slot == 0) {
    genPolygon(pipleLine, &quad, texture, NULL, &c, 1);
    tm->addSlot(key, (unsigned int)c.x, (unsigned int)c.y);
    return 1;
  }
  /* persistence off: the original call, unchanged */
  genPolygon(pipleLine, &quad, texture, NULL, &c, 0);
  return 1;
}

/* NBG0/NBG1 per-line sites: decide whether this field's raster can be skipped,
   emit the quad, and run the raster when it is needed, recording what it read.
   site is 3 (NBG0) or 6 (NBG1), matching the GLES pos_val. */
int VIDVulkan::genSlotPerLine(VdpPipeline ** pipleLine, vdp2draw_struct * slot_info,
                              vdp2draw_struct * raster_info, CharTexture * texture,
                              uint64_t key, int site) {
  int quad_only;
  u64 sig;
  const int twice = (s_vk_rs_last[site] == s_vk_rs_frame);

  s_vk_rs_last[site] = s_vk_rs_frame;
  VkRsPages();
  sig = VkRsSig(raster_info, vdp2width, vdp2height, tm->getWidth(), tm->getHeight());
  /* A site needed twice in one field overwrites its own slot with the second
     raster, so the stored content is only good for the first use. */
  quad_only = !twice && s_vk_rs[site].valid && s_vk_rs[site].sig == sig &&
              s_vk_rs[site].skips < 60 && VkRsGenHash(s_vk_rs[site].mask) == s_vk_rs[site].gh;

  if (genSlotPolygon(pipleLine, slot_info, texture, key, quad_only) == 0) {
    s_vk_rs[site].skips++;
    return 0;
  }
  VkRsBefore();
  drawMapPerLine(raster_info, texture);
  VkRsAfter(site, raster_info);
  s_vk_rs[site].sig = sig;
  s_vk_rs[site].valid = (texture->textdata != NULL);
  s_vk_rs[site].skips = 0;
  return 1;
}

int VIDVulkan::genPolygon(VdpPipeline ** pipleLine, vdp2draw_struct * input, CharTexture * output, float * colors, TextureCache * c, int cash_flg) {
  const int gp_on = gp_probe_on();
  double gp_t = gp_on ? gp_now() : 0.0;
  unsigned int x, y;
  VdpPipeline *program;
  //texturecoordinate_struct *tmp;
  float * vtxa;
  float q[4];
  YglPipelineId prg = PG_NORMAL;
  float * pos;
  //float * vtxa;

  const int CCRTMD = ((fixVdp2Regs->CCCTL >> 9) & 0x01); // hard/vdp2/hon/p12_14.htm#CCRTMD_

  if (input->colornumber >= 3) {

    if ((input->blendmode & 0x03) == VDP2_CC_NONE) {
      prg = PG_VDP2_NOBLEND;
    }
    else if ((input->blendmode & 0x03) == VDP2_CC_ADD) {
      prg = PG_VDP2_ADDBLEND;
    }
    else {
      if (CCRTMD == 0) {
        prg = PG_NORMAL; // src alpha
      }
      else {
        prg = PG_NORMAL_DSTALPHA; // dst alpha
      }
    }

    if (input->linescreen == 1) {
      prg = PG_LINECOLOR_INSERT;
      if (((Vdp2Regs->CCCTL >> 9) & 0x01)) {
        prg = PG_LINECOLOR_INSERT_DESTALPHA;
      }
    }

  }
  else {
    if ((input->blendmode & 0x03) == VDP2_CC_NONE) {
      prg = PG_VDP2_NOBLEND_CRAM;
    }
    else if ((input->blendmode & 0x03) == VDP2_CC_ADD) {
      prg = PG_VDP2_ADDCOLOR_CRAM;
    }
    else { // VDP2_CC_RATE
      if (CCRTMD == 0) {
        prg = PG_VDP2_NORMAL_CRAM; // src alpha
      }
      else {
        prg = PG_VDP2_NORMAL_CRAM_DSTALPHA; // dst alpha
      }

    }

    if (input->linescreen == 1) {
      prg = PG_LINECOLOR_INSERT_CRAM;
      if (((Vdp2Regs->CCCTL >> 9) & 0x01)) {
        prg = PG_LINECOLOR_INSERT_DESTALPHA_CRAM;
      }
    }
    else if (input->linescreen == 2) { // per line operation by HBLANK
      if (input->specialprimode == 2) {
        prg = PG_VDP2_NORMAL_CRAM_SPECIAL_PRIORITY_COLOROFFSET; // Assault Leynos 2
      }
      else {
        /* The per-line colour calculation is the effect pass below, and the
           layer itself is drawn into the offscreen target without blending. */
        prg = PG_VDP2_NOBLEND_CRAM;
      }
    }

    /* Special-priority mode 2 takes the per-tile priority out of the pattern
       byte and writes it as the fragment's depth, which needs a program that
       writes gl_FragDepth.  The common layer program deliberately has no depth
       write so it keeps early-Z; the GLES renderer selects a separate program
       for this case as well. */
    if (input->specialprimode == 2 && prg == PG_VDP2_NORMAL_CRAM)
      prg = PG_VDP2_CRAM_SPECIAL_PRIORITY;
  }

  /* GLES's precedence in YglQuad_in: the line colour insert runs inside the
     pass and overrides everything, then the per-line colour calculation, then
     blur, then mosaic.  A CRAM layer with special priority keeps its in-pass
     program instead of the per-line effect (that is the branch GLES takes). */
  VdpPipeline::LayerEffect effect = VdpPipeline::LAYER_EFFECT_NONE;
  if (input->linescreen != 1) {
    if (input->linescreen == 2) {
      if (!(input->colornumber < 3 && input->specialprimode == 2)) {
        effect = VdpPipeline::LAYER_EFFECT_PER_LINE;
      }
    }
    else if ((input->blendmode & VDP2_CC_BLUR) != 0) {
      effect = VdpPipeline::LAYER_EFFECT_BLUR;
    }
    else if (input->mosaicxmask != 1 || input->mosaicymask != 1) {
      effect = VdpPipeline::LAYER_EFFECT_MOSAIC;
    }
  }
#ifdef YAB_VK_FORCE_EFFECT
  /* TEMPORARY probe: hand a layer the effect path so the "does an effect layer
     keep its depth across the resume" case can be exercised on any content. */
  if (effect == VdpPipeline::LAYER_EFFECT_NONE) effect = VdpPipeline::LAYER_EFFECT_MOSAIC;
#endif

  if (*pipleLine == NULL) {
    *pipleLine = pipleLineFactory->getPipeline(prg, this, this->tm, this->vm);
  }
  else if ((*pipleLine)->prgid != prg) {
    if (gp_on) g_gp_switches++;
    pipleLineFactory->garbage(*pipleLine);
    *pipleLine = pipleLineFactory->getPipeline(prg, this, this->tm, this->vm);
  }

  program = *pipleLine;

  program->priority = input->priority;

  program->bwin0 = input->bEnWin0;
  program->logwin0 = input->WindowArea0;
  program->bwin1 = input->bEnWin1;
  program->logwin1 = input->WindowArea1;
  program->blendmode = input->blendmode;
  program->winmode = input->LogicWin;
  program->mosaic[0] = input->mosaicxmask;
  program->mosaic[1] = input->mosaicymask;
  program->specialPriority = input->specialprimode;
  program->interuput_texture = VK_NULL_HANDLE;
  program->lineTexture = (VkImageView)input->lineTexture;
  program->specialcolormode = input->specialcolormode;
  program->effect = effect;

  if (gp_on) { const double t = gp_now(); g_gp_ms[0] += t - gp_t; gp_t = t; }

  Vertex tmp[4];
  tmp[0].pos[0] = (input->vertices[0] - input->cx) * input->coordincx;
  tmp[0].pos[1] = input->vertices[1] * input->coordincy;
  tmp[0].pos[2] = (float)input->priorityOffset / 2.0f;
  tmp[0].pos[3] = 1.0f;

  tmp[1].pos[0] = (input->vertices[2] - input->cx) * input->coordincx;
  tmp[1].pos[1] = input->vertices[3] * input->coordincy;
  tmp[1].pos[2] = (float)input->priorityOffset / 2.0f;
  tmp[1].pos[3] = 1.0f;

  tmp[2].pos[0] = (input->vertices[4] - input->cx) * input->coordincx;
  tmp[2].pos[1] = input->vertices[5] * input->coordincy;
  tmp[2].pos[2] = (float)input->priorityOffset / 2.0f;
  tmp[2].pos[3] = 1.0f;

  tmp[3].pos[0] = (input->vertices[6] - input->cx) * input->coordincx;
  tmp[3].pos[1] = input->vertices[7] * input->coordincy;
  tmp[3].pos[2] = (float)input->priorityOffset / 2.0f;
  tmp[3].pos[3] = 1.0f;


  if (output != NULL) {
    tm->allocate(output, input->cellw, input->cellh, &x, &y);
  }
  else {
    x = c->x;
    y = c->y;
  }

  if (input->flipfunction & 0x1) {
    tmp[0].texCoord[0] = tmp[3].texCoord[0] = (float)((x + input->cellw) - ATLAS_BIAS);
    tmp[1].texCoord[0] = tmp[2].texCoord[0] = (float)((x)+ATLAS_BIAS);
  }
  else {
    tmp[0].texCoord[0] = tmp[3].texCoord[0] = (float)((x)+ATLAS_BIAS);
    tmp[1].texCoord[0] = tmp[2].texCoord[0] = (float)((x + input->cellw) - ATLAS_BIAS);
  }
  if (input->flipfunction & 0x2) {
    tmp[0].texCoord[1] = tmp[1].texCoord[1] = (float)((y + input->cellh - input->cy) - ATLAS_BIAS);
    tmp[2].texCoord[1] = tmp[3].texCoord[1] = (float)((y - input->cy) + ATLAS_BIAS);
  }
  else {
    tmp[0].texCoord[1] = tmp[1].texCoord[1] = (float)((y + input->cy) + ATLAS_BIAS);
    tmp[2].texCoord[1] = tmp[3].texCoord[1] = (float)((y + input->cy + input->cellh) - ATLAS_BIAS);
  }

  if (c != NULL && cash_flg == 1)
  {
    c->x = x;
    c->y = y;
  }

  if (input->dst == 1)
  {
    YglCalcTextureQ(input->vertices, q);

    tmp[0].texCoord[0] *= q[0];
    tmp[0].texCoord[1] *= q[0];
    tmp[1].texCoord[0] *= q[1];
    tmp[1].texCoord[1] *= q[1];
    tmp[2].texCoord[0] *= q[2];
    tmp[2].texCoord[1] *= q[2];
    tmp[3].texCoord[0] *= q[3];
    tmp[3].texCoord[1] *= q[3];

    tmp[0].texCoord[2] = 0.0f;
    tmp[0].texCoord[3] = q[0];
    tmp[1].texCoord[2] = 0.0f;
    tmp[1].texCoord[3] = q[1];
    tmp[2].texCoord[2] = 0.0f;
    tmp[2].texCoord[3] = q[2];
    tmp[3].texCoord[2] = 0.0f;
    tmp[3].texCoord[3] = q[3];

  }
  else {
    tmp[0].texCoord[2] = 0.0f;
    tmp[0].texCoord[3] = 1.0f;
    tmp[1].texCoord[2] = 0.0f;
    tmp[1].texCoord[3] = 1.0f;
    tmp[2].texCoord[2] = 0.0f;
    tmp[2].texCoord[3] = 1.0f;
    tmp[3].texCoord[2] = 0.0f;
    tmp[3].texCoord[3] = 1.0f;
  }

  program->color_offset_val[0] = (float)(input->cor) / 255.0f;
  program->color_offset_val[1] = (float)(input->cog) / 255.0f;
  program->color_offset_val[2] = (float)(input->cob) / 255.0f;
  program->color_offset_val[3] = 0;

  if (gp_on) { const double t = gp_now(); g_gp_ms[1] += t - gp_t; g_gp_calls++; }

  program->addQuad(tmp);

  return 0;
}

void VIDVulkan::genPolygonBack() {

  VdpPipeline *program;
  program = (VdpPipeline*)backPiepline;

  program->blendmode = (fixVdp2Regs->BKTAU & 0x8000);


  Vertex tmp[4] = {};
  tmp[0].pos[0] = 0;
  tmp[0].pos[1] = 0;
  tmp[0].pos[2] = 0;
  tmp[0].pos[3] = 1.0f;

  tmp[1].pos[0] = vdp2width;
  tmp[1].pos[1] = 0;
  tmp[1].pos[2] = 0;
  tmp[0].pos[3] = 1.0f;

  tmp[2].pos[0] = vdp2width;
  tmp[2].pos[1] = vdp2height;
  tmp[2].pos[2] = 0;
  tmp[0].pos[3] = 1.0f;

  tmp[3].pos[0] = 0;
  tmp[3].pos[1] = vdp2height;
  tmp[3].pos[2] = 0;
  tmp[0].pos[3] = 1.0f;

  /* The back screen is one quad per field, overwritten: the object outlives the
     field, so the count has to start at zero or the quad would accumulate. */
  program->clearQuads();
  program->addQuad(tmp);

  return;

}

int VIDVulkan::genPolygonRbg0(
  VdpPipeline ** pipleLine,
  vdp2draw_struct * input,
  CharTexture * output,
  TextureCache * c,
  TextureCache * line,
  int rbg_type) {
  unsigned int x, y;
  VdpPipeline *program;
  //texturecoordinate_struct *tmp;
  float * vtxa;
  float q[4];
  YglPipelineId prg = PG_NORMAL;
  float * pos;
  //float * vtxa;

  const int CCRTMD = ((fixVdp2Regs->CCCTL >> 9) & 0x01); // hard/vdp2/hon/p12_14.htm#CCRTMD_

  if (input->colornumber >= 3) {
    prg = PG_NORMAL;
    if ((input->blendmode & 0x03) == VDP2_CC_NONE) {
      prg = PG_VDP2_NOBLEND;
    }
    else if ((input->blendmode & 0x03) == VDP2_CC_ADD) {
      prg = PG_VDP2_ADDBLEND;
    }
    else {
      if (CCRTMD == 0) {
        prg = PG_NORMAL; // src alpha
      }
      else {
        prg = PG_NORMAL_DSTALPHA; // dst alpha
      }
    }

    if (input->lineTexture != 0) { // Line color blend screen blend is done in 2nd path
      prg = PG_VDP2_NOBLEND;
    }

    if (input->linescreen == 1) {
      prg = PG_LINECOLOR_INSERT;
      if (((Vdp2Regs->CCCTL >> 9) & 0x01)) {
        prg = PG_LINECOLOR_INSERT_DESTALPHA;
      }
    }
  }
  else {

    /* The port's blend-mode variants are this layer's normal program. */
    if ((input->blendmode & 0x03) == VDP2_CC_NONE) {
      prg = PG_VDP2_NOBLEND_CRAM;
    }
    else if ((input->blendmode & 0x03) == VDP2_CC_ADD) {
      prg = PG_VDP2_ADDCOLOR_CRAM;
    }
    else {
      if (CCRTMD == 0) {
        prg = PG_VDP2_NORMAL_CRAM;
      }
      else {
        prg = PG_VDP2_NORMAL_CRAM_DSTALPHA;
      }
    }

    if (line->x != -1 && VDP2_CC_NONE != input->blendmode) {
      prg = PG_VDP2_RBG_CRAM_LINE;
    }
    else if (input->mosaicxmask != 1 || input->mosaicymask != 1 ||
             (input->blendmode & VDP2_CC_BLUR) != 0) {
      /* This path's chain reaches mosaic/blur before linescreen (see the effect
         selection below), so such a layer does not insert line colours. */
      if (input->lineTexture != 0) { // Line color blend screen blend is done in 2nd path
        prg = PG_VDP2_NOBLEND_CRAM;
      }
    }
    else if (input->linescreen == 1) {
      prg = PG_LINECOLOR_INSERT_CRAM;
      if (((Vdp2Regs->CCCTL >> 9) & 0x01)) {
        prg = PG_LINECOLOR_INSERT_DESTALPHA_CRAM;
      }
    }
    else if (input->linescreen == 2) { // per line operation by HBLANK
      if (input->specialprimode == 2) {
        prg = PG_VDP2_NORMAL_CRAM_SPECIAL_PRIORITY_COLOROFFSET; // Assault Leynos 2
      }
      else {
        prg = PG_VDP2_NOBLEND_CRAM;
      }
    }
  }

  /* GLES's precedence, path by path: a 24-bit layer follows YglQuad_in (line
     colour insert, then per-line, then blur, then mosaic), while the 16-bit
     path's chain in YglQuadRbg0 is else-if, so there mosaic and blur are
     reached before linescreen.  RBG_CRAM_LINE draws the line colours itself. */
  VdpPipeline::LayerEffect effect = VdpPipeline::LAYER_EFFECT_NONE;
  if (!(input->colornumber < 3 && line->x != -1 && VDP2_CC_NONE != input->blendmode)) {
    if (input->colornumber >= 3) {
      if (input->linescreen != 1) {
        if (input->linescreen == 2) {
          effect = VdpPipeline::LAYER_EFFECT_PER_LINE;
        }
        else if ((input->blendmode & VDP2_CC_BLUR) != 0) {
          effect = VdpPipeline::LAYER_EFFECT_BLUR;
        }
        else if (input->mosaicxmask != 1 || input->mosaicymask != 1) {
          effect = VdpPipeline::LAYER_EFFECT_MOSAIC;
        }
      }
    }
    else {
      if (input->mosaicxmask != 1 || input->mosaicymask != 1) {
        effect = VdpPipeline::LAYER_EFFECT_MOSAIC;
      }
      else if ((input->blendmode & VDP2_CC_BLUR) != 0) {
        effect = VdpPipeline::LAYER_EFFECT_BLUR;
      }
      else if (input->linescreen == 2 && input->specialprimode != 2) {
        effect = VdpPipeline::LAYER_EFFECT_PER_LINE;
      }
#ifdef YAB_VK_FORCE_EFFECT
      if (effect == VdpPipeline::LAYER_EFFECT_NONE) effect = VdpPipeline::LAYER_EFFECT_MOSAIC;
#endif
    }
  }

  if (*pipleLine == NULL) {
    *pipleLine = pipleLineFactory->getPipeline(prg, this, this->tm, this->vm);
  }
  else if ((*pipleLine)->prgid != prg) {
    pipleLineFactory->garbage(*pipleLine);
    *pipleLine = pipleLineFactory->getPipeline(prg, this, this->tm, this->vm);
  }

  program = *pipleLine;
  program->priority = input->priority;

  program->colornumber = input->colornumber;
  program->bwin0 = input->bEnWin0;
  program->logwin0 = input->WindowArea0;
  program->bwin1 = input->bEnWin1;
  program->logwin1 = input->WindowArea1;
  program->winmode = input->LogicWin;
  program->lineTexture = (VkImageView)input->lineTexture;
  program->blendmode = input->blendmode;
  program->specialcolormode = input->specialcolormode;
  program->specialPriority = input->specialprimode;

  program->mosaic[0] = input->mosaicxmask;
  program->mosaic[1] = input->mosaicymask;
  program->effect = effect;

  program->color_offset_val[0] = (float)(input->cor) / 255.0f;
  program->color_offset_val[1] = (float)(input->cog) / 255.0f;
  program->color_offset_val[2] = (float)(input->cob) / 255.0f;
  program->color_offset_val[3] = 0;

  Vertex tmp[4];
  tmp[0].pos[0] = input->vertices[0];
  tmp[0].pos[1] = input->vertices[1];
  tmp[0].pos[2] = 0;
  tmp[0].pos[3] = 1.0f;

  tmp[1].pos[0] = input->vertices[2];
  tmp[1].pos[1] = input->vertices[3];
  tmp[1].pos[2] = 0;
  tmp[0].pos[3] = 1.0f;

  tmp[2].pos[0] = input->vertices[4];
  tmp[2].pos[1] = input->vertices[5];
  tmp[2].pos[2] = 0;
  tmp[0].pos[3] = 1.0f;

  tmp[3].pos[0] = input->vertices[6];
  tmp[3].pos[1] = input->vertices[7];
  tmp[3].pos[2] = 0;
  tmp[0].pos[3] = 1.0f;

  if (rbg_use_compute_shader) {

    if (rbg_type == 0)
      program->interuput_texture = rbgGenerator->getTexture(0);
    else
      program->interuput_texture = rbgGenerator->getTexture(1);

    tmp[0].texCoord[0] = tmp[3].texCoord[0] = 0;
    tmp[1].texCoord[0] = tmp[2].texCoord[0] = input->cellw;
    tmp[0].texCoord[1] = tmp[1].texCoord[1] = 0;
    tmp[2].texCoord[1] = tmp[3].texCoord[1] = input->cellh;

  }
  else {


    x = c->x;
    y = c->y;

    tmp[0].texCoord[0] = tmp[3].texCoord[0] = (float)((x)+ATLAS_BIAS);
    tmp[1].texCoord[0] = tmp[2].texCoord[0] = (float)((x + input->cellw) - ATLAS_BIAS);
    tmp[0].texCoord[1] = tmp[1].texCoord[1] = (float)((y)+ATLAS_BIAS);
    tmp[2].texCoord[1] = tmp[3].texCoord[1] = (float)((y + input->cellh) - ATLAS_BIAS);
  }


  if (line == NULL) {
    tmp[0].texCoord[2] = tmp[1].texCoord[2] = tmp[2].texCoord[2] = tmp[3].texCoord[2] = 0;
    tmp[0].texCoord[3] = tmp[1].texCoord[3] = tmp[2].texCoord[3] = tmp[3].texCoord[3] = 0;
  }
  else {
    tmp[0].texCoord[2] = (float)(line->x) + ATLAS_BIAS;
    tmp[0].texCoord[3] = (float)(line->y) + ATLAS_BIAS;

    tmp[1].texCoord[2] = (float)(line->x) + ATLAS_BIAS;
    tmp[1].texCoord[3] = (float)(line->y + 1) - ATLAS_BIAS;

    tmp[2].texCoord[2] = (float)(line->x + input->cellh) - ATLAS_BIAS;
    tmp[2].texCoord[3] = (float)(line->y + 1) - ATLAS_BIAS;

    tmp[3].texCoord[2] = (float)(line->x + input->cellh) - ATLAS_BIAS;
    tmp[3].texCoord[3] = (float)(line->y) + ATLAS_BIAS;
  }


  program->addQuad(tmp);

  return 0;
}

void VIDVulkan::drawNBG0() {
  vdp2draw_struct info = { 0 };
  CharTexture texture;
  TextureCache tmpc;
  int char_access = 0;
  int ptn_access = 0;
  info.dst = 0;
  info.uclipmode = 0;
  info.id = 0;
  info.coordincx = 1.0f;
  info.coordincy = 1.0f;
  info.cor = 0;
  info.cog = 0;
  info.cob = 0;
  info.enable = 0;
  info.cellh = 256;
  info.specialcolorfunction = 0;

  info.pipeline = (void*)(&pipleLineNBG0);
  if (pipleLineNBG0) {
    pipleLineNBG0->clearQuads();
  }

  for (int i = 0; i < 4; i++) {
    info.char_bank[i] = 0;
    info.pname_bank[i] = 0;
    for (int j = 0; j < 8; j++) {
      if (Vdp2External.AC_VRAM[i][j] == 0x04) {
        info.char_bank[i] = 1;
        char_access |= 1 << j;
      }
      if (Vdp2External.AC_VRAM[i][j] == 0x00) {
        info.pname_bank[i] = 1;
        ptn_access |= 1 << j;
      }
    }
  }

  if (fixVdp2Regs->BGON & 0x20)
  {
    // RBG1 mode
    info.enable = fixVdp2Regs->BGON & 0x20;
    if (!info.enable) return;

    // Read in Parameter B
    Vdp2ReadRotationTable(1, &paraB, fixVdp2Regs, Vdp2RamRender);

    if ((info.isbitmap = fixVdp2Regs->CHCTLA & 0x2) != 0)
    {
      // Bitmap Mode

      ReadBitmapSize(&info, fixVdp2Regs->CHCTLA >> 2, 0x3);

      info.charaddr = (fixVdp2Regs->MPOFR & 0x70) * 0x2000;
      info.paladdr = (fixVdp2Regs->BMPNA & 0x7) << 4;
      info.flipfunction = 0;
      info.specialfunction = 0;
    }
    else
    {
      // Tile Mode
      info.mapwh = 4;
      ReadPlaneSize(&info, fixVdp2Regs->PLSZ >> 12);
      ReadPatternData(&info, fixVdp2Regs->PNCN0, fixVdp2Regs->CHCTLA & 0x1);

      paraB.ShiftPaneX = 8 + info.planew;
      paraB.ShiftPaneY = 8 + info.planeh;
      paraB.MskH = (8 * 64 * info.planew) - 1;
      paraB.MskV = (8 * 64 * info.planeh) - 1;
      paraB.MaxH = 8 * 64 * info.planew * 4;
      paraB.MaxV = 8 * 64 * info.planeh * 4;

    }
    info.rotatenum = 1;
    //paraB.PlaneAddr = (void FASTCALL(*)(void *, int, Vdp2*))&Vdp2ParameterBPlaneAddr;
    paraB.coefenab = fixVdp2Regs->KTCTL & 0x100;
    paraB.charaddr = (fixVdp2Regs->MPOFR & 0x70) * 0x2000;
    ReadPlaneSizeR(&paraB, fixVdp2Regs->PLSZ >> 12);
    for (int i = 0; i < 16; i++)
    {
      Vdp2ParameterBPlaneAddr(&info, i, fixVdp2Regs);
      paraB.PlaneAddrv[i] = info.addr;
    }

    info.LineColorBase = 0x00;
    if (paraB.coefenab)
      info.GetRParam = (Vdp2GetRParam_func)vdp2RGetParamMode01WithK;
    else
      info.GetRParam = (Vdp2GetRParam_func)vdp2RGetParamMode01NoK;

    if (paraB.coefdatasize == 2)
    {
      if (paraB.coefmode < 3)
      {
        info.GetKValueB = vdp2rGetKValue1W;
      }
      else {
        info.GetKValueB = vdp2rGetKValue1Wm3;
      }

    }
    else {
      if (paraB.coefmode < 3)
      {
        info.GetKValueB = vdp2rGetKValue2W;
      }
      else {
        info.GetKValueB = vdp2rGetKValue2Wm3;
      }
    }
  }
  else if ((fixVdp2Regs->BGON & 0x1) || info.enable)
  {
    // NBG0 mode
    info.enable = fixVdp2Regs->BGON & 0x1;
    if (!info.enable) return;

    if ((info.isbitmap = fixVdp2Regs->CHCTLA & 0x2) != 0)
    {
      // Bitmap Mode

      ReadBitmapSize(&info, fixVdp2Regs->CHCTLA >> 2, 0x3);

      info.x = -((fixVdp2Regs->SCXIN0 & 0x7FF) % info.cellw);
      info.y = -((fixVdp2Regs->SCYIN0 & 0x7FF) % info.cellh);

      info.charaddr = (fixVdp2Regs->MPOFN & 0x7) * 0x20000;
      info.paladdr = (fixVdp2Regs->BMPNA & 0x7) << 4;
      info.flipfunction = 0;
      info.specialcolorfunction = (fixVdp2Regs->BMPNA & 0x10) >> 4;
      info.specialfunction = 0;
    }
    else
    {
      // Tile Mode
      info.mapwh = 2;

      ReadPlaneSize(&info, fixVdp2Regs->PLSZ);

      info.x = -((fixVdp2Regs->SCXIN0 & 0x7FF) % (512 * info.planew));
      info.y = -((fixVdp2Regs->SCYIN0 & 0x7FF) % (512 * info.planeh));
      ReadPatternData(&info, fixVdp2Regs->PNCN0, fixVdp2Regs->CHCTLA & 0x1);
    }

    if ((fixVdp2Regs->ZMXN0.all & 0x7FF00) == 0)
      info.coordincx = 1.0f;
    else
      info.coordincx = (float)65536 / (fixVdp2Regs->ZMXN0.all & 0x7FF00);

    switch (fixVdp2Regs->ZMCTL & 0x03)
    {
    case 0:
      info.maxzoom = 1.0f;
      break;
    case 1:
      info.maxzoom = 0.5f;
      //if( info.coordincx < 0.5f )  info.coordincx = 0.5f;
      break;
    case 2:
    case 3:
      info.maxzoom = 0.25f;
      //if( info.coordincx < 0.25f )  info.coordincx = 0.25f;
      break;
    }

    if ((fixVdp2Regs->ZMYN0.all & 0x7FF00) == 0)
      info.coordincy = 1.0f;
    else
      info.coordincy = (float)65536 / (fixVdp2Regs->ZMYN0.all & 0x7FF00);

    info.PlaneAddr = (void FASTCALL(*)(void *, int, Vdp2*))&Vdp2NBG0PlaneAddr;
  }
  else {
    return;
  }



  ReadMosaicData(&info, 0x1, fixVdp2Regs);

  info.transparencyenable = !(fixVdp2Regs->BGON & 0x100);
  info.specialprimode = fixVdp2Regs->SFPRMD & 0x3;
  info.specialcolormode = fixVdp2Regs->SFCCMD & 0x3;
  if (fixVdp2Regs->SFSEL & 0x1)
    info.specialcode = fixVdp2Regs->SFCODE >> 8;
  else
    info.specialcode = fixVdp2Regs->SFCODE & 0xFF;

  info.colornumber = (fixVdp2Regs->CHCTLA & 0x70) >> 4;
  int dest_alpha = ((fixVdp2Regs->CCCTL >> 9) & 0x01);

  info.blendmode = 0;

  // 12.13 blur
  if ((fixVdp2Regs->CCCTL & 0xF000) == 0xA000) {
    info.alpha = ((~fixVdp2Regs->CCRNA & 0x1F) << 3) + 0x7;
    info.blendmode |= VDP2_CC_BLUR;
  }


  // Enable Color Calculation
  if (fixVdp2Regs->CCCTL & 0x1)
  {
    // Color calculation ratio
    info.alpha = ((~fixVdp2Regs->CCRNA & 0x1F) << 3) + 0x7;

    // Color calculation mode bit
    if (fixVdp2Regs->CCCTL & 0x100) { // Add Color
      info.blendmode |= VDP2_CC_ADD;
      info.alpha = 0xFF;
    }
    else { // Use Color calculation ratio
      if (info.specialcolormode != 0 && dest_alpha) { // Just currently not supported
        info.blendmode |= VDP2_CC_NONE;
      }
      else {
        info.blendmode |= VDP2_CC_RATE;
      }
    }
    // Disable Color Calculation
  }
  else {

    // Use Destination Alpha 12.14 CCRTMD
    if (dest_alpha) {

      // Color calculation will not be operated.
      // But need to write alpha value
      info.alpha = ((~fixVdp2Regs->CCRNA & 0x1F) << 3) + 0x7;
    }
    else {
      info.alpha = 0xFF;
    }
    info.blendmode |= VDP2_CC_NONE;
  }


  generatePerLineColorCalcuration(&info, NBG0);
  info.linescreen = 0;
  if (fixVdp2Regs->LNCLEN & 0x1)
    info.linescreen = 1;

  info.coloroffset = (fixVdp2Regs->CRAOFA & 0x7) << 8;
  readVdp2ColorOffset(fixVdp2Regs, &info, 0x1);
  if (info.lineTexture != 0) {
    info.cor = 0;
    info.cog = 0;
    info.cob = 0;
    info.linescreen = 2;
  }
  info.linecheck_mask = 0x01;
  info.priority = fixVdp2Regs->PRINA & 0x7;

  if (!(info.enable & Vdp2External.disptoggle) || (info.priority == 0))
    return;

  // Window Mode
  info.bEnWin0 = (fixVdp2Regs->WCTLA >> 1) & 0x01;
  info.WindowArea0 = (fixVdp2Regs->WCTLA >> 0) & 0x01;
  info.bEnWin1 = (fixVdp2Regs->WCTLA >> 3) & 0x01;
  info.WindowArea1 = (fixVdp2Regs->WCTLA >> 2) & 0x01;
  info.LogicWin = (fixVdp2Regs->WCTLA >> 7) & 0x01;


  ReadLineScrollData(&info, fixVdp2Regs->SCRCTL & 0xFF, fixVdp2Regs->LSTA0.all);
  info.lineinfo = lineNBG0;
  genLineinfo(&info);
  Vdp2SetGetColor(&info);

  if (fixVdp2Regs->SCRCTL & 1)
  {
    info.isverticalscroll = 1;
    info.verticalscrolltbl = (fixVdp2Regs->VCSTA.all & 0x7FFFE) << 1;
    if (fixVdp2Regs->SCRCTL & 0x100)
      info.verticalscrollinc = 8;
    else
      info.verticalscrollinc = 4;
  }
  else
    info.isverticalscroll = 0;

  if (info.enable == 1)
  {
    // NBG0 draw
    if (info.isbitmap)
    {
      if (info.coordincx != 1.0f || info.coordincy != 1.0f || VDPLINE_SZ(info.islinescroll)) {
        info.sh = (fixVdp2Regs->SCXIN0 & 0x7FF);
        info.sv = (fixVdp2Regs->SCYIN0 & 0x7FF);
        info.x = 0;
        info.y = 0;
        info.vertices[0] = 0;
        info.vertices[1] = 0;
        info.vertices[2] = vdp2width;
        info.vertices[3] = 0;
        info.vertices[4] = vdp2width;
        info.vertices[5] = vdp2height;
        info.vertices[6] = 0;
        info.vertices[7] = vdp2height;
        vdp2draw_struct infotmp = info;
        infotmp.cellw = vdp2width;
        if (vdp2height >= 448)
          infotmp.cellh = (vdp2height >> 1);
        else
          infotmp.cellh = vdp2height;
        infotmp.cx = 0;
        infotmp.cy = 0;
        infotmp.coordincx = 1.0;
        infotmp.coordincy = 1.0;
        genSlotPolygon(&pipleLineNBG0, &infotmp, &texture, SLOT_KEY_NBG0_ZOOM);
        drawBitmapCoordinateInc(&info, &texture);
      }
      else {

        int xx, yy;
        int isCached = 0;

        if (info.islinescroll) // Nights Movie
        {
          info.sh = (fixVdp2Regs->SCXIN0 & 0x7FF);
          info.sv = (fixVdp2Regs->SCYIN0 & 0x7FF);
          info.x = 0;
          info.y = 0;
          info.vertices[0] = 0;
          info.vertices[1] = 0;
          info.vertices[2] = vdp2width;
          info.vertices[3] = 0;
          info.vertices[4] = vdp2width;
          info.vertices[5] = vdp2height;
          info.vertices[6] = 0;
          info.vertices[7] = vdp2height;
          vdp2draw_struct infotmp = info;
          infotmp.cellw = vdp2width;
          infotmp.cellh = vdp2height;
          infotmp.cx = 0;
          infotmp.cy = 0;
          infotmp.coordincx = 1.0;
          infotmp.coordincy = 1.0;
          genSlotPolygon(&pipleLineNBG0, &infotmp, &texture, SLOT_KEY_NBG0_LINE);
          drawBitmapLineScroll(&info, &texture);
        }
        else {
          yy = info.y;
          while (yy + info.y < vdp2height)
          {
            xx = info.x;
            while (xx + info.x < vdp2width)
            {
              info.vertices[0] = xx;
              info.vertices[1] = yy;
              info.vertices[2] = (xx + info.cellw);
              info.vertices[3] = yy;
              info.vertices[4] = (xx + info.cellw);
              info.vertices[5] = (yy + info.cellh);
              info.vertices[6] = xx;
              info.vertices[7] = (yy + info.cellh);

              if (isCached == 0)
              {
                genPolygon(&pipleLineNBG0, &info, &texture, NULL, &tmpc, 1);
                if (info.islinescroll) {
                  drawBitmapLineScroll(&info, &texture);
                }
                else {
                  drawBitmap(&info, &texture);
                }
                isCached = 1;
              }
              else {
                genPolygon(&pipleLineNBG0, &info, NULL, NULL, &tmpc, 0);
              }
              xx += info.cellw;
            }
            yy += info.cellh;
          }
        }
      }
    }
    else
    {
      /* If the line scroll table is an identity ramp (constant H, unit line zoom,
         V[i] - V[0] == i) the tiled path computes the same picture; redirect there
         like the GLES path does.  On redirection the constant offset of the ramp,
         which the pixel path would fold into sh/sv, belongs to x/y. */
      int pli_h0 = 0, pli_v0 = 0;
      const int pli_um = (info.islinescroll &&
                          PerLineIsIdentity(&info, vdp2height, &pli_h0, &pli_v0));
      if (info.islinescroll && !pli_um) {
        info.sh = (fixVdp2Regs->SCXIN0 & 0x7FF);
        info.sv = (fixVdp2Regs->SCYIN0 & 0x7FF);
        info.x = 0;
        info.y = 0;
        info.vertices[0] = 0;
        info.vertices[1] = 0;
        info.vertices[2] = vdp2width;
        info.vertices[3] = 0;
        info.vertices[4] = vdp2width;
        info.vertices[5] = vdp2height;
        info.vertices[6] = 0;
        info.vertices[7] = vdp2height;
        vdp2draw_struct infotmp = info;
        infotmp.cellw = vdp2width;
        /* interlace half: the raster writes every second screen line only, and the
           quad stretches the half-height slot over the full layer (as GLES does) */
        infotmp.cellh = (InterlaceHalfActive() && vdp2height >= 448) ? (vdp2height >> 1) : vdp2height;

        infotmp.flipfunction = 0;
        genSlotPerLine(&pipleLineNBG0, &infotmp, &info, &texture, SLOT_KEY_NBG0_PERLINE, 3);
      }
      else {
        info.x = (fixVdp2Regs->SCXIN0 & 0x7FF) + pli_h0;
        info.y = (fixVdp2Regs->SCYIN0 & 0x7FF) + pli_v0;
        drawMap(&info, &texture);
      }
    }
  }
  else
  {
    // RBG1 draw
    memcpy(&g_rgb1.info, &info, sizeof(info));
    drawRotation(&g_rgb1, &pipleLineNBG0);
  }

  if (pipleLineNBG0 != nullptr && pipleLineNBG0->getQuadCount() != 0) {
    pipleLineNBG0->probeLayer = 0;
    layers[info.priority].push_back(pipleLineNBG0);
  }


}

void VIDVulkan::drawNBG1() {
  vdp2draw_struct info = {};
  CharTexture texture;
  TextureCache tmpc;
  info.dst = 0;
  info.id = 1;
  info.uclipmode = 0;
  info.cor = 0;
  info.cog = 0;
  info.cob = 0;
  info.specialcolorfunction = 0;

  info.pipeline = (void*)(&pipleLineNBG1);
  if (pipleLineNBG1) {
    pipleLineNBG1->clearQuads();
  }

  info.enable = fixVdp2Regs->BGON & 0x2;
  if (!info.enable) return;

  int char_access = 0;
  int ptn_access = 0;

  for (int i = 0; i < 4; i++) {
    info.char_bank[i] = 0;
    info.pname_bank[i] = 0;
    for (int j = 0; j < 8; j++) {
      if (Vdp2External.AC_VRAM[i][j] == 0x05) {
        info.char_bank[i] = 1;
        char_access |= (1 << j);
      }
      if (Vdp2External.AC_VRAM[i][j] == 0x01) {
        info.pname_bank[i] = 1;
        ptn_access |= (1 << j);
      }
    }
  }

  info.transparencyenable = !(fixVdp2Regs->BGON & 0x200);
  info.specialprimode = (fixVdp2Regs->SFPRMD >> 2) & 0x3;

  info.colornumber = (fixVdp2Regs->CHCTLA & 0x3000) >> 12;

  if ((info.isbitmap = fixVdp2Regs->CHCTLA & 0x200) != 0)
  {
    ReadBitmapSize(&info, fixVdp2Regs->CHCTLA >> 10, 0x3);

    info.x = -((fixVdp2Regs->SCXIN1 & 0x7FF) % info.cellw);
    info.y = -((fixVdp2Regs->SCYIN1 & 0x7FF) % info.cellh);
    info.charaddr = ((fixVdp2Regs->MPOFN & 0x70) >> 4) * 0x20000;
    info.paladdr = (fixVdp2Regs->BMPNA & 0x700) >> 4;
    info.flipfunction = 0;
    info.specialfunction = 0;
    info.specialcolorfunction = (fixVdp2Regs->BMPNA & 0x1000) >> 4;
  }
  else
  {
    info.mapwh = 2;

    ReadPlaneSize(&info, fixVdp2Regs->PLSZ >> 2);

    info.x = -((fixVdp2Regs->SCXIN1 & 0x7FF) % (512 * info.planew));
    info.y = -((fixVdp2Regs->SCYIN1 & 0x7FF) % (512 * info.planeh));

    ReadPatternData(&info, fixVdp2Regs->PNCN1, fixVdp2Regs->CHCTLA & 0x100);
  }

  info.specialcolormode = (fixVdp2Regs->SFCCMD >> 2) & 0x3;
  if (fixVdp2Regs->SFSEL & 0x2)
    info.specialcode = fixVdp2Regs->SFCODE >> 8;
  else
    info.specialcode = fixVdp2Regs->SFCODE & 0xFF;

  ReadMosaicData(&info, 0x2, fixVdp2Regs);


  info.blendmode = 0;
  // 12.13 blur
  if ((fixVdp2Regs->CCCTL & 0xF000) == 0xC000) {
    info.alpha = ((~fixVdp2Regs->CCRNA & 0x1F00) >> 5) + 0x7;
    info.blendmode |= VDP2_CC_BLUR;
  }

  if (fixVdp2Regs->CCCTL & 0x2) {
    info.alpha = ((~fixVdp2Regs->CCRNA & 0x1F00) >> 5) + 0x7;
    if (fixVdp2Regs->CCCTL & 0x100) {
      info.blendmode |= VDP2_CC_ADD;
    }
    else {
      info.blendmode |= VDP2_CC_RATE;
    }
  }
  else {
    // 12.14 CCRTMD
    if (((fixVdp2Regs->CCCTL >> 9) & 0x01) == 0x01) {
      info.alpha = ((~fixVdp2Regs->CCRNA & 0x1F00) >> 5) + 0x7;
    }
    else {
      info.alpha = 0xFF;
    }
    info.blendmode |= VDP2_CC_NONE;
  }

  generatePerLineColorCalcuration(&info, NBG1);
  info.linescreen = 0;
  if (fixVdp2Regs->LNCLEN & 0x2)
    info.linescreen = 1;

  info.coloroffset = (fixVdp2Regs->CRAOFA & 0x70) << 4;
  readVdp2ColorOffset(fixVdp2Regs, &info, 0x2);
  if (info.lineTexture != 0) {
    info.cor = 0;
    info.cog = 0;
    info.cob = 0;
    info.linescreen = 2;
  }

  info.linecheck_mask = 0x02;

  if ((fixVdp2Regs->ZMXN1.all & 0x7FF00) == 0)
    info.coordincx = 1.0f;
  else
    info.coordincx = (float)65536 / (fixVdp2Regs->ZMXN1.all & 0x7FF00);

  switch ((fixVdp2Regs->ZMCTL >> 8) & 0x03)
  {
  case 0:
    info.maxzoom = 1.0f;
    break;
  case 1:
    info.maxzoom = 0.5f;
    //      if( info.coordincx < 0.5f )  info.coordincx = 0.5f;
    break;
  case 2:
  case 3:
    info.maxzoom = 0.25f;
    //      if( info.coordincx < 0.25f )  info.coordincx = 0.25f;
    break;
  }

  if ((fixVdp2Regs->ZMYN1.all & 0x7FF00) == 0)
    info.coordincy = 1.0f;
  else
    info.coordincy = (float)65536 / (fixVdp2Regs->ZMYN1.all & 0x7FF00);


  info.priority = (fixVdp2Regs->PRINA >> 8) & 0x7;;
  info.PlaneAddr = (void FASTCALL(*)(void *, int, Vdp2*))&Vdp2NBG1PlaneAddr;

  if (!(info.enable & Vdp2External.disptoggle) || (info.priority == 0) ||
    (fixVdp2Regs->BGON & 0x1 && (fixVdp2Regs->CHCTLA & 0x70) >> 4 == 4)) // If NBG0 16M mode is enabled, don't draw
    return;

  // Window Mode
  info.bEnWin0 = (fixVdp2Regs->WCTLA >> 9) & 0x01;
  info.WindowArea0 = (fixVdp2Regs->WCTLA >> 8) & 0x01;
  info.bEnWin1 = (fixVdp2Regs->WCTLA >> 11) & 0x01;
  info.WindowArea1 = (fixVdp2Regs->WCTLA >> 10) & 0x01;
  info.LogicWin = (fixVdp2Regs->WCTLA >> 15) & 0x01;


  ReadLineScrollData(&info, fixVdp2Regs->SCRCTL >> 8, fixVdp2Regs->LSTA1.all);
  info.lineinfo = lineNBG1;
  genLineinfo(&info);
  Vdp2SetGetColor(&info);

  if (fixVdp2Regs->SCRCTL & 0x100)
  {
    info.isverticalscroll = 1;
    if (fixVdp2Regs->SCRCTL & 0x1)
    {
      info.verticalscrolltbl = 4 + ((fixVdp2Regs->VCSTA.all & 0x7FFFE) << 1);
      info.verticalscrollinc = 8;
    }
    else
    {
      info.verticalscrolltbl = (fixVdp2Regs->VCSTA.all & 0x7FFFE) << 1;
      info.verticalscrollinc = 4;
    }
  }
  else
    info.isverticalscroll = 0;


  if (info.isbitmap)
  {

    if (info.coordincx != 1.0f || info.coordincy != 1.0f) {
      info.sh = (fixVdp2Regs->SCXIN1 & 0x7FF);
      info.sv = (fixVdp2Regs->SCYIN1 & 0x7FF);
      info.x = 0;
      info.y = 0;
      info.vertices[0] = 0;
      info.vertices[1] = 0;
      info.vertices[2] = vdp2width;
      info.vertices[3] = 0;
      info.vertices[4] = vdp2width;
      info.vertices[5] = vdp2height;
      info.vertices[6] = 0;
      info.vertices[7] = vdp2height;
      vdp2draw_struct infotmp = info;
      infotmp.cellw = vdp2width;
      if (vdp2height >= 448)
        infotmp.cellh = (vdp2height >> 1);
      else
        infotmp.cellh = vdp2height;
      infotmp.cx = 0;
      infotmp.cy = 0;
      infotmp.coordincx = 1.0;
      infotmp.coordincy = 1.0;
      genSlotPolygon(&pipleLineNBG1, &infotmp, &texture, SLOT_KEY_NBG1_ZOOM);
      drawBitmapCoordinateInc(&info, &texture);
    }
    else {

      int xx, yy;
      int isCached = 0;

      if (info.islinescroll) // Nights Movie
      {
        info.sh = (fixVdp2Regs->SCXIN1 & 0x7FF);
        info.sv = (fixVdp2Regs->SCYIN1 & 0x7FF);
        info.x = 0;
        info.y = 0;
        info.vertices[0] = 0;
        info.vertices[1] = 0;
        info.vertices[2] = vdp2width;
        info.vertices[3] = 0;
        info.vertices[4] = vdp2width;
        info.vertices[5] = vdp2height;
        info.vertices[6] = 0;
        info.vertices[7] = vdp2height;
        vdp2draw_struct infotmp = info;
        infotmp.cellw = vdp2width;
        infotmp.cellh = vdp2height;
        infotmp.flipfunction = 0;
        infotmp.cx = 0;
        infotmp.cy = 0;
        infotmp.coordincx = 1.0;
        infotmp.coordincy = 1.0;
        genSlotPolygon(&pipleLineNBG1, &infotmp, &texture, SLOT_KEY_NBG1_LINE);
        drawBitmapLineScroll(&info, &texture);


      }
      else {
        yy = info.y;
        while (yy + info.y < vdp2height)
        {
          xx = info.x;
          while (xx + info.x < vdp2width)
          {
            info.vertices[0] = xx;
            info.vertices[1] = yy;
            info.vertices[2] = (xx + info.cellw);
            info.vertices[3] = yy;
            info.vertices[4] = (xx + info.cellw);
            info.vertices[5] = (yy + info.cellh);
            info.vertices[6] = xx;
            info.vertices[7] = (yy + info.cellh);


            if (isCached == 0)
            {
              genPolygon(&pipleLineNBG1, &info, &texture, NULL, &tmpc, 1);
              if (info.islinescroll) {
                drawBitmapLineScroll(&info, &texture);
              }
              else {
                drawBitmap(&info, &texture);
              }
              isCached = 1;
            }
            else {
              genPolygon(&pipleLineNBG1, &info, NULL, NULL, &tmpc, 0);
            }
            xx += info.cellw;

          }
          yy += info.cellh;
        }
      }
    }
  }
  else {
    /* identity line scroll ramp: see the NBG0 site */
    int pli_h0 = 0, pli_v0 = 0;
    const int pli_um = (info.islinescroll &&
                        PerLineIsIdentity(&info, vdp2height, &pli_h0, &pli_v0));
    if (info.islinescroll && !pli_um) {
      info.sh = (fixVdp2Regs->SCXIN1 & 0x7FF);
      info.sv = (fixVdp2Regs->SCYIN1 & 0x7FF);
      info.x = 0;
      info.y = 0;
      info.vertices[0] = 0;
      info.vertices[1] = 0;
      info.vertices[2] = vdp2width;
      info.vertices[3] = 0;
      info.vertices[4] = vdp2width;
      info.vertices[5] = vdp2height;
      info.vertices[6] = 0;
      info.vertices[7] = vdp2height;
      vdp2draw_struct infotmp = info;
      infotmp.cellw = vdp2width;
      /* interlace half: see the NBG0 site */
      infotmp.cellh = (InterlaceHalfActive() && vdp2height >= 448) ? (vdp2height >> 1) : vdp2height;
      infotmp.flipfunction = 0;
      genSlotPerLine(&pipleLineNBG1, &infotmp, &info, &texture, SLOT_KEY_NBG1_PERLINE, 6);
    }
    else {
      info.x = (fixVdp2Regs->SCXIN1 & 0x7FF) + pli_h0;
      info.y = (fixVdp2Regs->SCYIN1 & 0x7FF) + pli_v0;
      drawMap(&info, &texture);
    }
  }

  if (pipleLineNBG1 != nullptr && pipleLineNBG1->getQuadCount() != 0) {
    pipleLineNBG1->probeLayer = 1;
    layers[info.priority].push_back(pipleLineNBG1);
  }

}

inline
int VIDVulkan::checkCharAccessPenalty(int char_access, int ptn_access) {
  if (vdp2width >= 640) {
    //if (char_access < ptn_access) {
    //  return -1;
    //}
    if (ptn_access & 0x01) { // T0
      // T0-T2
      if ((char_access & 0x07) != 0) {
        if (char_access < ptn_access) {
          return -1;
        }
        return 0;
      }
    }

    if (ptn_access & 0x02) { // T1
      // T1-T3
      if ((char_access & 0x0E) != 0) {
        if (char_access < ptn_access) {
          return -1;
        }
        return 0;
      }
    }

    if (ptn_access & 0x04) { // T2
      // T0,T2,T3
      if ((char_access & 0x0D) != 0) {
        if (char_access < ptn_access) {
          return -1;
        }
        return 0;
      }
    }

    if (ptn_access & 0x08) { // T3
      // T0,T1,T3
      if ((char_access & 0xB) != 0) {
        if (char_access < ptn_access) {
          return -1;
        }
        return 0;
      }
    }
    return -1;
  }
  else {

    if (ptn_access & 0x01) { // T0
      // T0-T2, T4-T7
      if ((char_access & 0xF7) != 0) {
        return 0;
      }
    }

    if (ptn_access & 0x02) { // T1
      // T0-T3, T5-T7
      if ((char_access & 0xEF) != 0) {
        return 0;
      }
    }

    if (ptn_access & 0x04) { // T2
      // T0-T3, T6-T7
      if ((char_access & 0xCF) != 0) {
        return 0;
      }
    }

    if (ptn_access & 0x08) { // T3
      // T0-T3, T7
      if ((char_access & 0x8F) != 0) {
        return 0;
      }
    }

    if (ptn_access & 0x10) { // T4
      // T0-T3
      if ((char_access & 0x0F) != 0) {
        return 0;
      }
    }

    if (ptn_access & 0x20) { // T5
      // T1-T3
      if ((char_access & 0x0E) != 0) {
        return 0;
      }
    }

    if (ptn_access & 0x40) { // T6
      // T2,T3
      if ((char_access & 0x0C) != 0) {
        return 0;
      }
    }

    if (ptn_access & 0x80) { // T7
      // T3
      if ((char_access & 0x08) != 0) {
        return 0;
      }
    }
    return -1;
  }
  return 0;
}



void VIDVulkan::drawNBG2() {
  vdp2draw_struct info = {};
  CharTexture texture;
  info.dst = 0;
  info.id = 2;
  info.uclipmode = 0;
  info.cor = 0;
  info.cog = 0;
  info.cob = 0;
  info.specialcolorfunction = 0;
  info.blendmode = 0;

  info.pipeline = (void*)(&pipleLineNBG2);
  if (pipleLineNBG2) {
    pipleLineNBG2->clearQuads();
  }

  info.enable = fixVdp2Regs->BGON & 0x4;
  if (!info.enable) return;
  info.transparencyenable = !(fixVdp2Regs->BGON & 0x400);
  info.specialprimode = (fixVdp2Regs->SFPRMD >> 4) & 0x3;

  info.colornumber = (fixVdp2Regs->CHCTLB & 0x2) >> 1;
  info.mapwh = 2;

  ReadPlaneSize(&info, fixVdp2Regs->PLSZ >> 4);
  info.x = -((fixVdp2Regs->SCXN2 & 0x7FF) % (512 * info.planew));
  info.y = -((fixVdp2Regs->SCYN2 & 0x7FF) % (512 * info.planeh));
  ReadPatternData(&info, fixVdp2Regs->PNCN2, fixVdp2Regs->CHCTLB & 0x1);

  ReadMosaicData(&info, 0x4, fixVdp2Regs);

  info.specialcolormode = (fixVdp2Regs->SFCCMD >> 4) & 0x3;
  if (fixVdp2Regs->SFSEL & 0x4)
    info.specialcode = fixVdp2Regs->SFCODE >> 8;
  else
    info.specialcode = fixVdp2Regs->SFCODE & 0xFF;

  info.blendmode = 0;

  // 12.13 blur
  if ((fixVdp2Regs->CCCTL & 0xF000) == 0xD000) {
    info.alpha = ((~fixVdp2Regs->CCRNB & 0x1F) << 3) + 0x7;
    info.blendmode |= VDP2_CC_BLUR;
  }


  if (fixVdp2Regs->CCCTL & 0x4)
  {
    info.alpha = ((~fixVdp2Regs->CCRNB & 0x1F) << 3) + 0x7;
    if (fixVdp2Regs->CCCTL & 0x100 /*&& info.specialcolormode == 0*/)
    {
      info.blendmode |= VDP2_CC_ADD;
    }
    else {
      info.blendmode |= VDP2_CC_RATE;
    }
  }
  else {
    // 12.14 CCRTMD
    if (((fixVdp2Regs->CCCTL >> 9) & 0x01) == 0x01) {
      info.alpha = ((~fixVdp2Regs->CCRNB & 0x1F) << 3) + 0x7;
    }
    else {
      info.alpha = 0xFF;
    }
    info.blendmode |= VDP2_CC_NONE;
  }


  generatePerLineColorCalcuration(&info, NBG2);
  info.linescreen = 0;
  if (fixVdp2Regs->LNCLEN & 0x4)
    info.linescreen = 1;

  info.coloroffset = fixVdp2Regs->CRAOFA & 0x700;
  readVdp2ColorOffset(fixVdp2Regs, &info, 0x4);

  if (info.lineTexture != 0) {
    info.linescreen = 2;
    info.cor = 0;
    info.cog = 0;
    info.cob = 0;
  }


  info.linecheck_mask = 0x04;
  info.coordincx = info.coordincy = 1;
  info.priority = fixVdp2Regs->PRINB & 0x7;;
  info.PlaneAddr = (void FASTCALL(*)(void *, int, Vdp2*))&Vdp2NBG2PlaneAddr;

  if (/*!(info.enable & Vdp2External.disptoggle) ||*/ (info.priority == 0) ||
    (fixVdp2Regs->BGON & 0x1 && (fixVdp2Regs->CHCTLA & 0x70) >> 4 >= 2)) // If NBG0 2048/32786/16M mode is enabled, don't draw
    return;

  // Window Mode
  info.bEnWin0 = (fixVdp2Regs->WCTLB >> 1) & 0x01;
  info.WindowArea0 = (fixVdp2Regs->WCTLB >> 0) & 0x01;
  info.bEnWin1 = (fixVdp2Regs->WCTLB >> 3) & 0x01;
  info.WindowArea1 = (fixVdp2Regs->WCTLB >> 2) & 0x01;
  info.LogicWin = (fixVdp2Regs->WCTLB >> 7) & 0x01;

  //Vdp2SetGetColor(&info); ToDO

  info.islinescroll = 0;
  info.linescrolltbl = 0;
  info.lineinc = 0;
  info.isverticalscroll = 0;

  int xoffset = 0;
  {
    int char_access = 0;
    int ptn_access = 0;

    for (int i = 0; i < 4; i++) {
      info.char_bank[i] = 0;
      info.pname_bank[i] = 0;
      for (int j = 0; j < 8; j++) {
        if (Vdp2External.AC_VRAM[i][j] == 0x06) {
          info.char_bank[i] = 1;
          char_access |= (1 << j);
        }
        if (Vdp2External.AC_VRAM[i][j] == 0x02) {
          info.pname_bank[i] = 1;
          ptn_access |= (1 << j);
        }
      }
    }

    // Setting miss of cycle patten need to plus 8 dot vertical 
    if (checkCharAccessPenalty(char_access, ptn_access) != 0) {
      xoffset = -8;
    }
  }

  if ((*Vdp2External.perline_alpha & 0x100) != 0) {
    TextureCache tmpc;
    info.sh = 0;
    info.sv = 0;
    info.x = 0;
    info.y = 0;
    info.vertices[0] = 0;
    info.vertices[1] = 0;
    info.vertices[2] = vdp2width;
    info.vertices[3] = 0;
    info.vertices[4] = vdp2width;
    info.vertices[5] = vdp2height;
    info.vertices[6] = 0;
    info.vertices[7] = vdp2height;
    vdp2draw_struct infotmp = info;
    infotmp.cellw = vdp2width;
    infotmp.cellh = vdp2height;
    infotmp.flipfunction = 0;
    genSlotPolygon(&pipleLineNBG2, &infotmp, &texture, SLOT_KEY_NBG2);
    drawMapPerLineNbg23(&info, &texture, 2, xoffset);
  }
  else {
    info.x = (fixVdp2Regs->SCXN2 & 0x7FF) + xoffset;
    info.y = fixVdp2Regs->SCYN2 & 0x7FF;
    drawMap(&info, &texture);
  }


  if (pipleLineNBG2 != nullptr && pipleLineNBG2->getQuadCount() != 0) {
    pipleLineNBG2->probeLayer = 2;
    layers[info.priority].push_back(pipleLineNBG2);
  }

}

void VIDVulkan::drawNBG3() {
  vdp2draw_struct info = {};
  CharTexture texture;
  info.id = 3;
  info.dst = 0;
  info.uclipmode = 0;
  info.cor = 0;
  info.cog = 0;
  info.cob = 0;
  info.specialcolorfunction = 0;
  info.blendmode = 0;

  info.pipeline = (void*)(&pipleLineNBG3);
  if (pipleLineNBG3) {
    pipleLineNBG3->clearQuads();
  }

  info.enable = fixVdp2Regs->BGON & 0x8;
  if (!info.enable) return;
  info.transparencyenable = !(fixVdp2Regs->BGON & 0x800);
  info.specialprimode = (fixVdp2Regs->SFPRMD >> 6) & 0x3;

  info.colornumber = (fixVdp2Regs->CHCTLB & 0x20) >> 5;

  info.mapwh = 2;

  ReadPlaneSize(&info, fixVdp2Regs->PLSZ >> 6);
  info.x = -((fixVdp2Regs->SCXN3 & 0x7FF) % (512 * info.planew));
  info.y = -((fixVdp2Regs->SCYN3 & 0x7FF) % (512 * info.planeh));
  ReadPatternData(&info, fixVdp2Regs->PNCN3, fixVdp2Regs->CHCTLB & 0x10);

  ReadMosaicData(&info, 0x8, fixVdp2Regs);

  info.specialcolormode = (fixVdp2Regs->SFCCMD >> 6) & 0x03;
  if (fixVdp2Regs->SFSEL & 0x8)
    info.specialcode = fixVdp2Regs->SFCODE >> 8;
  else
    info.specialcode = fixVdp2Regs->SFCODE & 0xFF;

  // 12.13 blur
  if ((fixVdp2Regs->CCCTL & 0xF000) == 0xE000) {
    info.alpha = ((~fixVdp2Regs->CCRNB & 0x1F00) >> 5) + 0x7;
    info.blendmode |= VDP2_CC_BLUR;
  }

  if (fixVdp2Regs->CCCTL & 0x8)
  {
    info.alpha = ((~fixVdp2Regs->CCRNB & 0x1F00) >> 5) + 0x7;
    if (fixVdp2Regs->CCCTL & 0x100)
    {
      info.blendmode |= VDP2_CC_ADD;
    }
    else {
      info.blendmode |= VDP2_CC_RATE;
    }
  }
  else {
    // 12.14 CCRTMD
    if (((fixVdp2Regs->CCCTL >> 9) & 0x01) == 0x01) {
      info.alpha = ((~fixVdp2Regs->CCRNB & 0x1F00) >> 5) + 0x7;
    }
    else {
      info.alpha = 0xFF;
    }

    info.blendmode |= VDP2_CC_NONE;
  }


  generatePerLineColorCalcuration(&info, NBG3);
  info.linescreen = 0;
  if (fixVdp2Regs->LNCLEN & 0x8)
    info.linescreen = 1;


  info.coloroffset = (fixVdp2Regs->CRAOFA & 0x7000) >> 4;
  readVdp2ColorOffset(fixVdp2Regs, &info, 0x8);
  if (info.lineTexture != 0) {
    info.cor = 0;
    info.cog = 0;
    info.cob = 0;
    info.linescreen = 2;
  }

  info.linecheck_mask = 0x08;
  info.coordincx = info.coordincy = 1;

  info.priority = (fixVdp2Regs->PRINB >> 8) & 0x7;
  info.PlaneAddr = (void FASTCALL(*)(void *, int, Vdp2*))&Vdp2NBG3PlaneAddr;

  if (!(info.enable & Vdp2External.disptoggle) || (info.priority == 0) ||
    (fixVdp2Regs->BGON & 0x1 && (fixVdp2Regs->CHCTLA & 0x70) >> 4 == 4) || // If NBG0 16M mode is enabled, don't draw
    (fixVdp2Regs->BGON & 0x2 && (fixVdp2Regs->CHCTLA & 0x3000) >> 12 >= 2)) // If NBG1 2048/32786 is enabled, don't draw
    return;

  // Window Mode
  info.bEnWin0 = (fixVdp2Regs->WCTLB >> 9) & 0x01;
  info.WindowArea0 = (fixVdp2Regs->WCTLB >> 8) & 0x01;
  info.bEnWin1 = (fixVdp2Regs->WCTLB >> 11) & 0x01;
  info.WindowArea1 = (fixVdp2Regs->WCTLB >> 10) & 0x01;
  info.LogicWin = (fixVdp2Regs->WCTLB >> 15) & 0x01;

  //Vdp2SetGetColor(&info); TODO

  int xoffset = 0;
  {
    int char_access = 0;
    int ptn_access = 0;
    for (int i = 0; i < 4; i++) {
      info.char_bank[i] = 0;
      info.pname_bank[i] = 0;
      for (int j = 0; j < 8; j++) {
        if (Vdp2External.AC_VRAM[i][j] == 0x07) {
          info.char_bank[i] = 1;
          char_access |= (1 << j);
        }
        if (Vdp2External.AC_VRAM[i][j] == 0x03) {
          info.pname_bank[i] = 1;
          ptn_access |= (1 << j);
        }
      }
    }
    // Setting miss of cycle patten need to plus 8 dot vertical
    if (checkCharAccessPenalty(char_access, ptn_access) != 0) {
      xoffset = -8;
    }
  }

  if ((*Vdp2External.perline_alpha & 0x80) != 0) {
    TextureCache tmpc;
    info.sh = 0;
    info.sv = 0;
    info.x = 0;
    info.y = 0;
    info.vertices[0] = 0;
    info.vertices[1] = 0;
    info.vertices[2] = vdp2width;
    info.vertices[3] = 0;
    info.vertices[4] = vdp2width;
    info.vertices[5] = vdp2height;
    info.vertices[6] = 0;
    info.vertices[7] = vdp2height;
    vdp2draw_struct infotmp = info;
    infotmp.cellw = vdp2width;
    infotmp.cellh = vdp2height;
    infotmp.flipfunction = 0;
    genSlotPolygon(&pipleLineNBG3, &infotmp, &texture, SLOT_KEY_NBG3);
    drawMapPerLineNbg23(&info, &texture, 3, xoffset);
  }
  else {
    info.x = (fixVdp2Regs->SCXN3 & 0x7FF) + xoffset;
    info.y = fixVdp2Regs->SCYN3 & 0x7FF;
    drawMap(&info, &texture);
  }

  if (pipleLineNBG3 != nullptr && pipleLineNBG3->getQuadCount() != 0) {
    pipleLineNBG3->probeLayer = 3;
    layers[info.priority].push_back(pipleLineNBG3);
  }


}

void VIDVulkan::drawRBG0() {
  vdp2draw_struct  * info = &g_rgb0.info;
  g_rgb0.rgb_type = 0;

  info->dst = 0;
  info->id = 4;
  info->uclipmode = 0;
  info->cor = 0;
  info->cog = 0;
  info->cob = 0;
  info->specialcolorfunction = 0;
  info->enable = fixVdp2Regs->BGON & 0x10;

  info->pipeline = (void*)(&pipleLineRBG0);
  if (pipleLineRBG0) {
    pipleLineRBG0->clearQuads();
  }


  if (!info->enable) return;
  info->priority = fixVdp2Regs->PRIR & 0x7;
  if (!(info->enable & Vdp2External.disptoggle) || (info->priority == 0)) {

    if (Vdp1Regs->TVMR & 0x02) {
      Vdp2ReadRotationTable(0, &paraA, fixVdp2Regs, Vdp2RamRender);
    }
    return;
  }

  for (int i = 0; i < 4; i++) {
    g_rgb0.info.char_bank[i] = 1;
    g_rgb0.info.pname_bank[i] = 1;
    g_rgb1.info.char_bank[i] = 1;
    g_rgb1.info.pname_bank[i] = 1;
  }

  generatePerLineColorCalcuration(info, RBG0);

  info->transparencyenable = !(fixVdp2Regs->BGON & 0x1000);
  info->specialprimode = (fixVdp2Regs->SFPRMD >> 8) & 0x3;

  info->colornumber = (fixVdp2Regs->CHCTLB & 0x7000) >> 12;

  info->bEnWin0 = (fixVdp2Regs->WCTLC >> 1) & 0x01;
  info->WindowArea0 = (fixVdp2Regs->WCTLC >> 0) & 0x01;

  info->bEnWin1 = (fixVdp2Regs->WCTLC >> 3) & 0x01;
  info->WindowArea1 = (fixVdp2Regs->WCTLC >> 2) & 0x01;

  info->LogicWin = (fixVdp2Regs->WCTLC >> 7) & 0x01;

  info->islinescroll = 0;
  info->linescrolltbl = 0;
  info->lineinc = 0;

  Vdp2ReadRotationTable(0, &paraA, fixVdp2Regs, Vdp2RamRender);
  Vdp2ReadRotationTable(1, &paraB, fixVdp2Regs, Vdp2RamRender);
  A0_Updated = 0;
  A1_Updated = 0;
  B0_Updated = 0;
  B1_Updated = 0;

  //paraA.PlaneAddr = (void FASTCALL(*)(void *, int, Vdp2*))&Vdp2ParameterAPlaneAddr;
  //paraB.PlaneAddr = (void FASTCALL(*)(void *, int, Vdp2*))&Vdp2ParameterBPlaneAddr;
  paraA.charaddr = (fixVdp2Regs->MPOFR & 0x7) * 0x20000;
  paraB.charaddr = (fixVdp2Regs->MPOFR & 0x70) * 0x2000;
  ReadPlaneSizeR(&paraA, fixVdp2Regs->PLSZ >> 8);
  ReadPlaneSizeR(&paraB, fixVdp2Regs->PLSZ >> 12);



  if (paraA.coefdatasize == 2)
  {
    if (paraA.coefmode < 3)
    {
      info->GetKValueA = vdp2rGetKValue1W;
    }
    else {
      info->GetKValueA = vdp2rGetKValue1Wm3;
    }

  }
  else {
    if (paraA.coefmode < 3)
    {
      info->GetKValueA = vdp2rGetKValue2W;
    }
    else {
      info->GetKValueA = vdp2rGetKValue2Wm3;
    }
  }

  if (paraB.coefdatasize == 2)
  {
    if (paraB.coefmode < 3)
    {
      info->GetKValueB = vdp2rGetKValue1W;
    }
    else {
      info->GetKValueB = vdp2rGetKValue1Wm3;
    }

  }
  else {
    if (paraB.coefmode < 3)
    {
      info->GetKValueB = vdp2rGetKValue2W;
    }
    else {
      info->GetKValueB = vdp2rGetKValue2Wm3;
    }
  }

  info->pWinInfo = nullptr;
  if (fixVdp2Regs->RPMD == 0x00)
  {
    if (!(paraA.coefenab))
    {
      info->GetRParam = (Vdp2GetRParam_func)vdp2RGetParamMode00NoK;
    }
    else {
      info->GetRParam = (Vdp2GetRParam_func)vdp2RGetParamMode00WithK;
    }

  }
  else if (fixVdp2Regs->RPMD == 0x01)
  {
    if (!(paraB.coefenab))
    {
      info->GetRParam = (Vdp2GetRParam_func)vdp2RGetParamMode01NoK;
    }
    else {
      info->GetRParam = (Vdp2GetRParam_func)vdp2RGetParamMode01WithK;
    }

  }
  else if (fixVdp2Regs->RPMD == 0x02)
  {
    if (!(paraA.coefenab))
    {
      info->GetRParam = (Vdp2GetRParam_func)vdp2RGetParamMode02NoK;
    }
    else {
      if (paraB.coefenab)
        info->GetRParam = (Vdp2GetRParam_func)vdp2RGetParamMode02WithKAWithKB;
      else
        info->GetRParam = (Vdp2GetRParam_func)vdp2RGetParamMode02WithKA;
    }

  }
  else if (fixVdp2Regs->RPMD == 0x03)
  {
    // Enable Window0(RPW0E)?
    if (((fixVdp2Regs->WCTLD >> 1) & 0x01) == 0x01)
    {
      info->pWinInfo = windowRenderer->getVdp2WindowInfo(0);
      // RPW0A( inside = 0, outside = 1 )
      info->WindwAreaMode = (fixVdp2Regs->WCTLD & 0x01);
      // Enable Window1(RPW1E)?
    }
    else if (((fixVdp2Regs->WCTLD >> 3) & 0x01) == 0x01)
    {
      info->pWinInfo = windowRenderer->getVdp2WindowInfo(1);
      // RPW1A( inside = 0, outside = 1 )
      info->WindwAreaMode = ((fixVdp2Regs->WCTLD >> 2) & 0x01);
      // Bad Setting Both Window is disabled
    }
    else {
      info->pWinInfo = windowRenderer->getVdp2WindowInfo(0);
      info->WindwAreaMode = (fixVdp2Regs->WCTLD & 0x01);
    }

    if (paraA.coefenab == 0 && paraB.coefenab == 0)
    {
      info->GetRParam = (Vdp2GetRParam_func)vdp2RGetParamMode03NoK;
    }
    else if (paraA.coefenab && paraB.coefenab == 0)
    {
      info->GetRParam = (Vdp2GetRParam_func)vdp2RGetParamMode03WithKA;
    }
    else if (paraA.coefenab == 0 && paraB.coefenab)
    {
      info->GetRParam = (Vdp2GetRParam_func)vdp2RGetParamMode03WithKB;
    }
    else if (paraA.coefenab && paraB.coefenab)
    {
      info->GetRParam = (Vdp2GetRParam_func)vdp2RGetParamMode03WithK;
    }
  }


  paraA.screenover = (fixVdp2Regs->PLSZ >> 10) & 0x03;
  paraB.screenover = (fixVdp2Regs->PLSZ >> 14) & 0x03;



  // Figure out which Rotation Parameter we're uqrt
  switch (fixVdp2Regs->RPMD & 0x3)
  {
  case 0:
    // Parameter A
    info->rotatenum = 0;
    info->rotatemode = 0;
    info->PlaneAddr = (void FASTCALL(*)(void *, int, Vdp2*))&Vdp2ParameterAPlaneAddr;
    break;
  case 1:
    // Parameter B
    info->rotatenum = 1;
    info->rotatemode = 0;
    info->PlaneAddr = (void FASTCALL(*)(void *, int, Vdp2*))&Vdp2ParameterBPlaneAddr;
    break;
  case 2:
    // Parameter A+B switched via coefficients
    // FIX ME(need to figure out which Parameter is being used)
  case 3:
  default:
    // Parameter A+B switched via rotation parameter window
    // FIX ME(need to figure out which Parameter is being used)
    info->rotatenum = 0;
    info->rotatemode = 1 + (fixVdp2Regs->RPMD & 0x1);
    info->PlaneAddr = (void FASTCALL(*)(void *, int, Vdp2*))&Vdp2ParameterAPlaneAddr;
    break;
  }



  if ((info->isbitmap = fixVdp2Regs->CHCTLB & 0x200) != 0)
  {
    // Bitmap Mode
    ReadBitmapSize(info, fixVdp2Regs->CHCTLB >> 10, 0x1);

    if (info->rotatenum == 0)
      // Parameter A
      info->charaddr = (fixVdp2Regs->MPOFR & 0x7) * 0x20000;
    else
      // Parameter B
      info->charaddr = (fixVdp2Regs->MPOFR & 0x70) * 0x2000;

    info->paladdr = (fixVdp2Regs->BMPNB & 0x7) << 4;
    info->flipfunction = 0;
    info->specialfunction = 0;
  }
  else
  {
    int i;
    // Tile Mode
    info->mapwh = 4;

    if (info->rotatenum == 0)
      // Parameter A
      ReadPlaneSize(info, fixVdp2Regs->PLSZ >> 8);
    else
      // Parameter B
      ReadPlaneSize(info, fixVdp2Regs->PLSZ >> 12);

    ReadPatternData(info, fixVdp2Regs->PNCR, fixVdp2Regs->CHCTLB & 0x100);

    paraA.ShiftPaneX = 8 + paraA.planew;
    paraA.ShiftPaneY = 8 + paraA.planeh;
    paraB.ShiftPaneX = 8 + paraB.planew;
    paraB.ShiftPaneY = 8 + paraB.planeh;

    paraA.MskH = (8 * 64 * paraA.planew) - 1;
    paraA.MskV = (8 * 64 * paraA.planeh) - 1;
    paraB.MskH = (8 * 64 * paraB.planew) - 1;
    paraB.MskV = (8 * 64 * paraB.planeh) - 1;

    paraA.MaxH = 8 * 64 * paraA.planew * 4;
    paraA.MaxV = 8 * 64 * paraA.planeh * 4;
    paraB.MaxH = 8 * 64 * paraB.planew * 4;
    paraB.MaxV = 8 * 64 * paraB.planeh * 4;

    if (paraA.screenover == OVERMODE_512)
    {
      paraA.MaxH = 512;
      paraA.MaxV = 512;
    }

    if (paraB.screenover == OVERMODE_512)
    {
      paraB.MaxH = 512;
      paraB.MaxV = 512;
    }

    for (i = 0; i < 16; i++)
    {
      Vdp2ParameterAPlaneAddr(info, i, fixVdp2Regs);
      paraA.PlaneAddrv[i] = info->addr;
      Vdp2ParameterBPlaneAddr(info, i, fixVdp2Regs);
      paraB.PlaneAddrv[i] = info->addr;
    }
  }

  ReadMosaicData(info, 0x10, fixVdp2Regs);

  info->specialcolormode = (fixVdp2Regs->SFCCMD >> 8) & 0x03;
  if (fixVdp2Regs->SFSEL & 0x10)
    info->specialcode = fixVdp2Regs->SFCODE >> 8;
  else
    info->specialcode = fixVdp2Regs->SFCODE & 0xFF;

  info->blendmode = VDP2_CC_NONE;
  if ((fixVdp2Regs->LNCLEN & 0x10) == 0x00)
  {
    info->LineColorBase = 0x00;
    paraA.lineaddr = 0xFFFFFFFF;
    paraB.lineaddr = 0xFFFFFFFF;
  }
  else {
    //      info->alpha = 0xFF;
    info->LineColorBase = ((fixVdp2Regs->LCTA.all) & 0x7FFFF) << 1;
    if (info->LineColorBase >= 0x80000) info->LineColorBase = 0x00;
    paraA.lineaddr = 0xFFFFFFFF;
    paraB.lineaddr = 0xFFFFFFFF;
  }

  info->blendmode = 0;

  // 12.13 blur
  if ((fixVdp2Regs->CCCTL & 0xF000) == 0x9000) {
    info->alpha = ((~fixVdp2Regs->CCRR & 0x1F) << 3) + 0x7;
    info->blendmode |= VDP2_CC_BLUR;
  }

  if ((fixVdp2Regs->CCCTL & 0x010) == 0x10) {
    info->alpha = ((~fixVdp2Regs->CCRR & 0x1F) << 3) + 0x7;
    if (fixVdp2Regs->CCCTL & 0x100) {
      info->blendmode |= VDP2_CC_ADD;
    }
    else {
      info->blendmode |= VDP2_CC_RATE;
    }
  }
  else {
    // 12.14 CCRTMD
    if (((fixVdp2Regs->CCCTL >> 9) & 0x01) == 0x01) {
      info->alpha = ((~fixVdp2Regs->CCRR & 0x1F) << 3) + 0x7;
    }
    else {
      info->alpha = 0xFF;
    }
    info->blendmode |= VDP2_CC_NONE;
  }

  info->coloroffset = (fixVdp2Regs->CRAOFB & 0x7) << 8;

  readVdp2ColorOffset(fixVdp2Regs, info, 0x10);
  info->linecheck_mask = 0x10;
  info->coordincx = info->coordincy = 1;

  // Window Mode
  info->bEnWin0 = (fixVdp2Regs->WCTLC >> 1) & 0x01;
  info->WindowArea0 = (fixVdp2Regs->WCTLC >> 0) & 0x01;
  info->bEnWin1 = (fixVdp2Regs->WCTLC >> 3) & 0x01;
  info->WindowArea1 = (fixVdp2Regs->WCTLC >> 2) & 0x01;
  info->LogicWin = (fixVdp2Regs->WCTLC >> 7) & 0x01;

  Vdp2SetGetColor(info);
  drawRotation(&g_rgb0, &pipleLineRBG0);

  if (pipleLineRBG0 != nullptr && pipleLineRBG0->getQuadCount() != 0) {
    pipleLineRBG0->probeLayer = 4;
    layers[info->priority].push_back(pipleLineRBG0);
  }

}

void VIDVulkan::drawRotation(RBGDrawInfo * rbg, VdpPipeline ** pipleLine)
{
  VkSplitScope vk_split_scope_(4);
  vdp2draw_struct *info = &rbg->info;
  int rgb_type = rbg->rgb_type;
  CharTexture *texture = &rbg->texture;
  CharTexture *line_texture = &rbg->line_texture;

  uint32_t x, y;
  int cellw, cellh;
  int oldcellx = -1, oldcelly = -1;
  int lineInc = fixVdp2Regs->LCTA.part.U & 0x8000 ? 2 : 0;
  int linecl = 0xFF;
  Vdp2 * regs;
  if ((fixVdp2Regs->CCCTL >> 5) & 0x01) {
    linecl = ((~fixVdp2Regs->CCRLB & 0x1F) << 3) + 0x7;
  }


  if (vdp2height >= 448) lineInc <<= 1;
  if (vdp2height >= 448) rbg->vres = (vdp2height >> 1); else rbg->vres = vdp2height;
  if (vdp2width >= 640) rbg->hres = (vdp2width >> 1); else rbg->hres = vdp2width;


  switch (rbgResolutionMode) {
  case RBG_RES_ORIGINAL:
    rbg->rotate_mval_h = 1.0f;
    rbg->rotate_mval_v = 1.0f;
    rbg->hres = rbg->hres * rbg->rotate_mval_h;
    rbg->vres = rbg->vres * rbg->rotate_mval_v;
    break;
  case RBG_RES_2x:
    rbg->rotate_mval_h = 2.0f;
    rbg->rotate_mval_v = 2.0f;
    rbg->hres = rbg->hres * rbg->rotate_mval_h;
    rbg->vres = rbg->vres * rbg->rotate_mval_v;
    break;
  case RBG_RES_720P:
    rbg->rotate_mval_h = 1280.0f / rbg->hres;
    rbg->rotate_mval_v = 720.0f / rbg->vres;
    rbg->hres = 1280;
    rbg->vres = 720;
    break;
  case RBG_RES_1080P:
    rbg->rotate_mval_h = 1920.0f / rbg->hres;
    rbg->rotate_mval_v = 1080.0f / rbg->vres;
    rbg->hres = 1920;
    rbg->vres = 1080;
    break;
  case RBG_RES_FIT_TO_EMULATION:
    rbg->rotate_mval_h = (float)_device_width / rbg->hres;
    rbg->rotate_mval_v = (float)_device_height / rbg->vres;
    rbg->hres = _device_width;
    rbg->vres = _device_height;
    break;
  default:
    rbg->rotate_mval_h = 1.0;
    rbg->rotate_mval_v = 1.0;
    break;
  }

  if (rbg_use_compute_shader) {
    rbgGenerator->init(this, rbg->hres, rbg->vres);
  }

  info->vertices[0] = 0;
  info->vertices[1] = 0;
  info->vertices[2] = vdp2width;
  info->vertices[3] = 0;
  info->vertices[4] = vdp2width;
  info->vertices[5] = vdp2height;
  info->vertices[6] = 0;
  info->vertices[7] = vdp2height;
  cellw = info->cellw;
  cellh = info->cellh;
  info->cellw = rbg->hres;
  info->cellh = rbg->vres;
  info->flipfunction = 0;
  info->linescreen = 0;
  info->cor = 0x00;
  info->cog = 0x00;
  info->cob = 0x00;

  if (fixVdp2Regs->RPMD != 0) rbg->useb = 1;
  if (rgb_type == 0x04) rbg->useb = 1;

  if (!info->isbitmap)
  {
    oldcellx = -1;
    oldcelly = -1;
    rbg->pagesize = info->pagewh*info->pagewh;
    rbg->patternshift = (2 + info->patternwh);
  }
  else
  {
    oldcellx = 0;
    oldcelly = 0;
    rbg->pagesize = 0;
    rbg->patternshift = 0;
  }

  regs = Vdp2RestoreRegs(3, Vdp2LinesRender);
  if (regs) readVdp2ColorOffset(regs, info, info->linecheck_mask);

  if (info->lineTexture != 0) {
    info->cor = 0;
    info->cog = 0;
    info->cob = 0;
    info->linescreen = 2;
  }

#if 0 // ToDo
  if (rbg->async) {

    u64 cacheaddr = 0x80000000BAD;
    YglTMAllocate(_Ygl->texture_manager, &rbg->texture, info->cellw, info->cellh, &x, &y);
    rbg->c.x = x;
    rbg->c.y = y;
    YglCacheAdd(_Ygl->texture_manager, cacheaddr, &rbg->c);
    info->cellw = cellw;
    info->cellh = cellh;
    curret_rbg = rbg;



    rbg->line_texture.textdata = NULL;
    if (info->LineColorBase != 0)
    {
      rbg->line_info.blendmode = 0;
      rbg->LineColorRamAdress = (T1ReadWord(Vdp2RamRender, info->LineColorBase) & 0x7FF);// +info->coloroffset;

      u64 cacheaddr = 0xA0000000DAD;
      YglTMAllocate(_Ygl->texture_manager, &rbg->line_texture, rbg->vres, 1, &x, &y);
      rbg->cline.x = x;
      rbg->cline.y = y;
      YglCacheAdd(_Ygl->texture_manager, cacheaddr, &rbg->cline);

    }
    else {
      rbg->LineColorRamAdress = 0x00;
      rbg->cline.x = -1;
      rbg->cline.y = -1;
      rbg->line_texture.textdata = NULL;
      rbg->line_texture.w = 0;
    }



    if (Vdp2DrawRotationThread_running == 0) {
      Vdp2DrawRotationThread_running = 1;
      g_rotate_mtx = YabThreadCreateMutex();
      YabThreadLock(g_rotate_mtx);
      YabThreadStart(YAB_THREAD_VIDSOFT_LAYER_RBG0, Vdp2DrawRotationThread, NULL);
    }
    Vdp2RgbTextureSync();
    YGL_THREAD_DEBUG("Vdp2DrawRotation in %d\n", curret_rbg->vdp2_sync_flg);
    curret_rbg->vdp2_sync_flg = RBG_REQ_RENDER;
    YabThreadUnLock(g_rotate_mtx);
    YGL_THREAD_DEBUG("Vdp2DrawRotation out %d\n", curret_rbg->vdp2_sync_flg);
  }
  else {
#endif
    u64 cacheaddr = 0x90000000BAD;

    rbg->vdp2_sync_flg = -1;
    if (rbg_use_compute_shader == 0) {
      /* Rotation backgrounds are regenerated every field, so they get a fixed
         position too (the GLES side does the same in RbgSlotAllocate). */
      unsigned int sx = 0, sy = 0;
      const int slot = tm->slotLookup(cacheaddr, (unsigned int)info->cellw, (unsigned int)info->cellh, &sx, &sy);
      if (slot == 1) {
        rbg->c.x = (float)sx;
        rbg->c.y = (float)sy;
        rbg->texture.w = (int)tm->getWidth() - (int)info->cellw;
        rbg->texture.textdata = (uint32_t *)tm->data() + (size_t)sy * tm->getWidth() + sx;
      }
      else {
        tm->allocate(&rbg->texture, info->cellw, info->cellh, &x, &y);
        rbg->c.x = x;
        rbg->c.y = y;
        tm->addCache(cacheaddr, &rbg->c);
      }
    }
    info->cellw = cellw;
    info->cellh = cellh;

    rbg->line_texture.textdata = NULL;
    if (info->LineColorBase != 0)
    {
      rbg->line_info.blendmode = 0;
      rbg->LineColorRamAdress = (T1ReadWord(Vdp2RamRender, info->LineColorBase) & 0x7FF);// +info->coloroffset;

      u64 cacheaddr = 0xA0000000DAD;
      unsigned int lx = 0, ly = 0;
      const int lslot = tm->slotLookup(cacheaddr, (unsigned int)rbg->vres, 1, &lx, &ly);
      if (lslot == 1) {
        rbg->cline.x = (float)lx;
        rbg->cline.y = (float)ly;
        rbg->line_texture.w = (int)tm->getWidth() - (int)rbg->vres;
        rbg->line_texture.textdata = (uint32_t *)tm->data() + (size_t)ly * tm->getWidth() + lx;
      }
      else {
        tm->allocate(&rbg->line_texture, rbg->vres, 1, &x, &y);
        rbg->cline.x = x;
        rbg->cline.y = y;
        tm->addCache(cacheaddr, &rbg->cline);
      }

    }
    else {
      rbg->LineColorRamAdress = 0x00;
      rbg->cline.x = -1;
      rbg->cline.y = -1;
      rbg->line_texture.textdata = NULL;
      rbg->line_texture.w = 0;
    }

    drawRotation_in(rbg);

    //if (rbg_use_compute_shader == 0) {
    rbg->info.cellw = rbg->hres;
    rbg->info.cellh = rbg->vres;
    rbg->info.flipfunction = 0;
    genPolygonRbg0(pipleLine, &rbg->info, NULL, &rbg->c, &rbg->cline, rbg->rgb_type);
    //}
    //else {
    //  curret_rbg = rbg;
    //}
#if 0 // ToDo
  }
#endif
}

#define ceilf(a) ((a)+0.99999f)

static inline int vdp2rGetKValue(vdp2rotationparameter_struct * parameter, float i) {
  float kval;
  int   kdata;
  int h = ceilf(parameter->KtablV + (parameter->deltaKAx * i));
  if (parameter->coefdatasize == 2) {
    if (parameter->k_mem_type == 0) { // vram
      kdata = T1ReadWord(Vdp2RamRender, (parameter->coeftbladdr + (int)(h << 1)) & 0x7FFFF);
    }
    else { // cram
      kdata = Vdp2ColorRamReadWord(((parameter->coeftbladdr + (int)(h << 1)) & 0x7FF) + 0x800);
    }
    if (kdata & 0x8000) { return 0; }
    kval = (float)(signed)((kdata & 0x7FFF) | (kdata & 0x4000 ? 0x8000 : 0x0000)) / 1024.0f;
    switch (parameter->coefmode) {
    case 0:  parameter->kx = kval; parameter->ky = kval; break;
    case 1:  parameter->kx = kval; break;
    case 2:  parameter->ky = kval; break;
    case 3:  /*ToDo*/  break;
    }
  }
  else {
    if (parameter->k_mem_type == 0) { // vram
      kdata = T1ReadLong(Vdp2RamRender, (parameter->coeftbladdr + (int)(h << 2)) & 0x7FFFF);
    }
    else { // cram
      kdata = Vdp2ColorRamReadLong(((parameter->coeftbladdr + (int)(h << 2)) & 0x7FF) + 0x800);
    }
    parameter->lineaddr = (kdata >> 24) & 0x7F;
    if (kdata & 0x80000000) { return 0; }
    kval = (float)(int)((kdata & 0x00FFFFFF) | (kdata & 0x00800000 ? 0xFF800000 : 0x00000000)) / (65536.0f);
    switch (parameter->coefmode) {
    case 0:  parameter->kx = kval; parameter->ky = kval; break;
    case 1:  parameter->kx = kval; break;
    case 2:  parameter->ky = kval; break;
    case 3:  /*ToDo*/  break;
    }
  }
  return 1;
}

static inline u16 Vdp2ColorRamGetColorRaw(u32 colorindex) {
  switch (Vdp2Internal.ColorMode)
  {
  case 0:
  case 1:
  {
    colorindex <<= 1;
    return T2ReadWord(Vdp2ColorRam, colorindex & 0xFFF);
  }
  case 2:
  {
    colorindex <<= 2;
    colorindex &= 0xFFF;
    return T2ReadWord(Vdp2ColorRam, colorindex);
  }
  default: break;
  }
  return 0;
}


inline void setSpecialPriority(vdp2draw_struct *info, u8 dot, u32 * cramindex) {
  int priority;
  if (info->specialprimode == 2) {
    priority = info->priority & 0xE;
    if (info->specialfunction & 1) {
      if (PixelIsSpecialPriority(info->specialcode, dot))
      {
        priority |= 1;
      }
    }
    (*cramindex) |= priority << 16;
  }
}


static inline u32 Vdp2RotationFetchPixel(vdp2draw_struct *info, int x, int y, int cellw)
{
  u32 dot;
  u32 cramindex;
  u32 alpha = info->alpha;
  u8 lowdot = 0x00;
  switch (info->colornumber)
  {
  case 0: // 4 BPP
    dot = T1ReadByte(Vdp2RamRender, ((info->charaddr + (((y * cellw) + x) >> 1)) & 0x7FFFF));
    if (!(x & 0x1)) dot >>= 4;
    if (!(dot & 0xF) && info->transparencyenable) return 0x00000000;
    else {
      cramindex = (info->coloroffset + ((info->paladdr << 4) | (dot & 0xF)));
      setSpecialPriority(info, dot, &cramindex);
      switch (info->specialcolormode)
      {
      case 1: if (info->specialcolorfunction == 0) { alpha = 0xFF; } break;
      case 2:
        if (info->specialcolorfunction == 0) { alpha = 0xFF; }
        else { if ((info->specialcode & (1 << ((dot & 0xF) >> 1))) == 0) { alpha = 0xFF; } }
        break;
      case 3:
        if (((Vdp2ColorRamGetColorRaw(cramindex) & 0x8000) == 0)) { alpha = 0xFF; }
        break;
      }
      return   cramindex | alpha << 24;
    }
  case 1: // 8 BPP
    dot = T1ReadByte(Vdp2RamRender, ((info->charaddr + (y * cellw) + x) & 0x7FFFF));
    if (!(dot & 0xFF) && info->transparencyenable) return 0x00000000;
    else {
      cramindex = info->coloroffset + ((info->paladdr << 4) | (dot & 0xFF));
      setSpecialPriority(info, dot, &cramindex);
      switch (info->specialcolormode)
      {
      case 1: if (info->specialcolorfunction == 0) { alpha = 0xFF; } break;
      case 2:
        if (info->specialcolorfunction == 0) { alpha = 0xFF; }
        else { if ((info->specialcode & (1 << ((dot & 0xF) >> 1))) == 0) { alpha = 0xFF; } }
        break;
      case 3:
        if (((Vdp2ColorRamGetColorRaw(cramindex) & 0x8000) == 0)) { alpha = 0xFF; }
        break;
      }
      return   cramindex | alpha << 24;
    }
  case 2: // 16 BPP(palette)
    dot = T1ReadWord(Vdp2RamRender, ((info->charaddr + ((y * cellw) + x) * 2) & 0x7FFFF));
    if ((dot == 0) && info->transparencyenable) return 0x00000000;
    else {
      cramindex = (info->coloroffset + dot);
      setSpecialPriority(info, dot, &cramindex);
      switch (info->specialcolormode)
      {
      case 1: if (info->specialcolorfunction == 0) { alpha = 0xFF; } break;
      case 2:
        if (info->specialcolorfunction == 0) { alpha = 0xFF; }
        else { if ((info->specialcode & (1 << ((dot & 0xF) >> 1))) == 0) { alpha = 0xFF; } }
        break;
      case 3:
        if (((Vdp2ColorRamGetColorRaw(cramindex) & 0x8000) == 0)) { alpha = 0xFF; }
        break;
      }
      return   cramindex | alpha << 24;
    }
  case 3: // 16 BPP(RGB)
    dot = T1ReadWord(Vdp2RamRender, ((info->charaddr + ((y * cellw) + x) * 2) & 0x7FFFF));
    if (!(dot & 0x8000) && info->transparencyenable) return 0x00000000;
    else return SAT2YAB1(alpha, dot);
  case 4: // 32 BPP
    dot = T1ReadLong(Vdp2RamRender, ((info->charaddr + ((y * cellw) + x) * 4) & 0x7FFFF));
    if (!(dot & 0x80000000) && info->transparencyenable) return 0x00000000;
    else return SAT2YAB2(alpha, (dot >> 16), dot);
  default:
    return 0;
  }
}


void VIDVulkan::drawRotation_in(RBGDrawInfo * rbg) {

  if (rbg == NULL) return;

  vdp2draw_struct *info = &rbg->info;
  int rgb_type = rbg->rgb_type;
  CharTexture *texture = &rbg->texture;
  CharTexture *line_texture = &rbg->line_texture;

  float i, j;
  int x, y;
  int cellw, cellh;
  int oldcellx = -1, oldcelly = -1;
  u32 color;
  int vres, hres;
  int h, h2;
  int v, v2;
  int lineInc = fixVdp2Regs->LCTA.part.U & 0x8000 ? 2 : 0;
  int linecl = 0xFF;
  vdp2rotationparameter_struct *parameter;
  Vdp2 * regs;
  if ((fixVdp2Regs->CCCTL >> 5) & 0x01) {
    linecl = ((~fixVdp2Regs->CCRLB & 0x1F) << 3) + 0x7;
  }

  if (vdp2height >= 448) {
    lineInc <<= 1;
    info->drawh = (vdp2height >> 1);
    info->hres_shift = 1;
  }
  else {
    info->hres_shift = 0;
    info->drawh = vdp2height;
  }

  vres = rbg->vres / rbg->rotate_mval_v;
  hres = rbg->hres / rbg->rotate_mval_h;
  cellw = rbg->info.cellw;
  cellh = rbg->info.cellh;
  regs = Vdp2RestoreRegs(3, Vdp2LinesRender);

  x = 0;
  y = 0;
  u32 lineaddr = 0;
  if (rgb_type == 0)
  {
    paraA.dx = paraA.A * paraA.deltaX + paraA.B * paraA.deltaY;
    paraA.dy = paraA.D * paraA.deltaX + paraA.E * paraA.deltaY;
    paraA.Xp = paraA.A * (paraA.Px - paraA.Cx) +
      paraA.B * (paraA.Py - paraA.Cy) +
      paraA.C * (paraA.Pz - paraA.Cz) + paraA.Cx + paraA.Mx;
    paraA.Yp = paraA.D * (paraA.Px - paraA.Cx) +
      paraA.E * (paraA.Py - paraA.Cy) +
      paraA.F * (paraA.Pz - paraA.Cz) + paraA.Cy + paraA.My;
  }

  if (rbg->useb)
  {
    paraB.dx = paraB.A * paraB.deltaX + paraB.B * paraB.deltaY;
    paraB.dy = paraB.D * paraB.deltaX + paraB.E * paraB.deltaY;
    paraB.Xp = paraB.A * (paraB.Px - paraB.Cx) + paraB.B * (paraB.Py - paraB.Cy)
      + paraB.C * (paraB.Pz - paraB.Cz) + paraB.Cx + paraB.Mx;
    paraB.Yp = paraB.D * (paraB.Px - paraB.Cx) + paraB.E * (paraB.Py - paraB.Cy)
      + paraB.F * (paraB.Pz - paraB.Cz) + paraB.Cy + paraB.My;
  }

  paraA.over_pattern_name = fixVdp2Regs->OVPNRA;
  paraB.over_pattern_name = fixVdp2Regs->OVPNRB;

  if (rbg_use_compute_shader) {
    rbgGenerator->update(rbg, paraA, paraB);

    if (info->LineColorBase != 0) {
      const float vstep = 1.0 / rbg->rotate_mval_v;
      j = 0.0f;
      int lvres = rbg->vres;
      if (vres >= 480) {
        lvres >>= 1;
      }
      for (int jj = 0; jj < lvres; jj++) {
        if ((fixVdp2Regs->LCTA.part.U & 0x8000) != 0) {
          rbg->LineColorRamAdress = T1ReadWord(Vdp2RamRender, info->LineColorBase + lineInc * (int)(j));
          *line_texture->textdata = rbg->LineColorRamAdress | (linecl << 24);
          line_texture->textdata++;
          if (vres >= 480) {
            *line_texture->textdata = rbg->LineColorRamAdress | (linecl << 24);
            line_texture->textdata++;
          }
        }
        else {
          *line_texture->textdata = rbg->LineColorRamAdress;
          line_texture->textdata++;
        }
        j += vstep;
      }
    }

    return;
  }

  const float vstep = 1.0 / rbg->rotate_mval_v;
  const float hstep = 1.0 / rbg->rotate_mval_h;
  //for (j = 0; j < vres; j += vstep)
  j = 0.0f;
  for (int jj = 0; jj < rbg->vres; jj++)
  {
#if 0 // PERLINE
    Vdp2 * regs = Vdp2RestoreRegs(j, Vdp2LinesRender);
#endif

    if (rgb_type == 0) {
#if 0 // PERLINE
      paraA.charaddr = (regs->MPOFR & 0x7) * 0x20000;
      ReadPlaneSizeR(&paraA, regs->PLSZ >> 8);
      for (i = 0; i < 16; i++) {
        paraA.PlaneAddr(info, i, regs);
        paraA.PlaneAddrv[i] = info->addr;
      }
#endif
      paraA.Xsp = paraA.A * ((paraA.Xst + paraA.deltaXst * j) - paraA.Px) +
        paraA.B * ((paraA.Yst + paraA.deltaYst * j) - paraA.Py) +
        paraA.C * (paraA.Zst - paraA.Pz);

      paraA.Ysp = paraA.D * ((paraA.Xst + paraA.deltaXst *j) - paraA.Px) +
        paraA.E * ((paraA.Yst + paraA.deltaYst * j) - paraA.Py) +
        paraA.F * (paraA.Zst - paraA.Pz);

      paraA.KtablV = paraA.deltaKAst* j;
    }
    if (rbg->useb)
    {
#if 0 // PERLINE
      Vdp2ReadRotationTable(1, &paraB, regs, Vdp2RamRender);
      paraB.dx = paraB.A * paraB.deltaX + paraB.B * paraB.deltaY;
      paraB.dy = paraB.D * paraB.deltaX + paraB.E * paraB.deltaY;
      paraB.Xp = paraB.A * (paraB.Px - paraB.Cx) + paraB.B * (paraB.Py - paraB.Cy)
        + paraB.C * (paraB.Pz - paraB.Cz) + paraB.Cx + paraB.Mx;
      paraB.Yp = paraB.D * (paraB.Px - paraB.Cx) + paraB.E * (paraB.Py - paraB.Cy)
        + paraB.F * (paraB.Pz - paraB.Cz) + paraB.Cy + paraB.My;

      ReadPlaneSize(info, regs->PLSZ >> 12);
      ReadPatternData(info, regs->PNCN0, regs->CHCTLA & 0x1);

      paraB.charaddr = (regs->MPOFR & 0x70) * 0x2000;
      ReadPlaneSizeR(&paraB, regs->PLSZ >> 12);
      for (i = 0; i < 16; i++) {
        paraB.PlaneAddr(info, i, regs);
        paraB.PlaneAddrv[i] = info->addr;
      }
#endif
      paraB.Xsp = paraB.A * ((paraB.Xst + paraB.deltaXst * j) - paraB.Px) +
        paraB.B * ((paraB.Yst + paraB.deltaYst * j) - paraB.Py) +
        paraB.C * (paraB.Zst - paraB.Pz);

      paraB.Ysp = paraB.D * ((paraB.Xst + paraB.deltaXst * j) - paraB.Px) +
        paraB.E * ((paraB.Yst + paraB.deltaYst * j) - paraB.Py) +
        paraB.F * (paraB.Zst - paraB.Pz);

      paraB.KtablV = paraB.deltaKAst * j;
    }

    if (info->LineColorBase != 0)
    {
      if ((fixVdp2Regs->LCTA.part.U & 0x8000) != 0) {
        rbg->LineColorRamAdress = T1ReadWord(Vdp2RamRender, info->LineColorBase + lineInc * (int)(j));
        *line_texture->textdata = rbg->LineColorRamAdress | (linecl << 24);
        line_texture->textdata++;
      }
      else {
        *line_texture->textdata = rbg->LineColorRamAdress;
        line_texture->textdata++;
      }
    }

    if (regs) readVdp2ColorOffset(regs, info, info->linecheck_mask);
    //for (i = 0; i < hres; i += hstep)
    i = 0.0;
    for (int ii = 0; ii < rbg->hres; ii++)
    {
      /*
            if (Vdp2CheckWindowDot( info, (int)i, (int)j) == 0) {
              *(texture->textdata++) = 0x00000000;
              continue; // may be faster than GPU
            }
      */
      switch (fixVdp2Regs->RPMD | rgb_type) {
      case 0:
        parameter = &paraA;
        if (parameter->coefenab) {
          if (vdp2rGetKValue(parameter, i) == 0) {
            *(texture->textdata++) = 0x00000000;
            i += hstep;
            continue;
          }
        }
        break;
      case 1:
        parameter = &paraB;
        if (parameter->coefenab) {
          if (vdp2rGetKValue(parameter, i) == 0) {
            *(texture->textdata++) = 0x00000000;
            i += hstep;
            continue;
          }
        }
        break;
      case 2:
        if (!(paraA.coefenab)) {
          parameter = &paraA;
        }
        else {
          if (paraB.coefenab) {
            parameter = &paraA;
            if (vdp2rGetKValue(parameter, i) == 0) {
              parameter = &paraB;
              if (vdp2rGetKValue(parameter, i) == 0) {
                *(texture->textdata++) = 0x00000000;
                i += hstep;
                continue;
              }
            }
          }
          else {
            parameter = &paraA;
            if (vdp2rGetKValue(parameter, i) == 0) {
              paraB.lineaddr = paraA.lineaddr;
              parameter = &paraB;
            }
            else {
              int a = 0;
            }
          }
        }
        break;
      default:
        parameter = info->GetRParam(info, (int)i, (int)j);
        break;
      }
      if (parameter == NULL)
      {
        *(texture->textdata++) = 0x00000000;
        i += hstep;
        continue;
      }

      float fh = (parameter->kx * (parameter->Xsp + parameter->dx * i) + parameter->Xp);
      float fv = (parameter->ky * (parameter->Ysp + parameter->dy * i) + parameter->Yp);
      h = fh;
      v = fv;

      //v = jj;
      //h = ii;

      if (info->isbitmap)
      {

        switch (parameter->screenover) {
        case OVERMODE_REPEAT:
          h &= cellw - 1;
          v &= cellh - 1;
          break;
        case OVERMODE_SELPATNAME:
          VDP2LOG("Screen-over mode 1 not implemented");
          h &= cellw - 1;
          v &= cellh - 1;
          break;
        case OVERMODE_TRANSE:
          if ((h < 0) || (h >= cellw) || (v < 0) || (v >= cellh)) {
            *(texture->textdata++) = 0x0;
            i += hstep;
            continue;
          }
          break;
        case OVERMODE_512:
          if ((h < 0) || (h > 512) || (v < 0) || (v > 512)) {
            *(texture->textdata++) = 0x00;
            i += hstep;
            continue;
          }
        }
        // Fetch Pixel
        info->charaddr = parameter->charaddr;
        color = Vdp2RotationFetchPixel(info, h, v, cellw);
      }
      else
      {
        // Tile
        int planenum;
        switch (parameter->screenover) {
        case OVERMODE_TRANSE:
          if ((h < 0) || (h >= parameter->MaxH) || (v < 0) || (v >= parameter->MaxV)) {
            *(texture->textdata++) = 0x00;
            i += hstep;
            continue;
          }
          x = h;
          y = v;
          if ((x >> rbg->patternshift) != oldcellx || (y >> rbg->patternshift) != oldcelly) {
            oldcellx = x >> rbg->patternshift;
            oldcelly = y >> rbg->patternshift;

            // Calculate which plane we're dealing with
            planenum = (x >> parameter->ShiftPaneX) + ((y >> parameter->ShiftPaneY) << 2);
            x &= parameter->MskH;
            y &= parameter->MskV;
            info->addr = parameter->PlaneAddrv[planenum];

            // Figure out which page it's on(if plane size is not 1x1)
            info->addr += (((y >> 9) * rbg->pagesize * info->planew) +
              ((x >> 9) * rbg->pagesize) +
              (((y & 511) >> rbg->patternshift) * info->pagewh) +
              ((x & 511) >> rbg->patternshift)) << info->patterndatasize;

            getPatternAddr(info); // Heh, this could be optimized
          }
          break;
        case OVERMODE_512:
          if ((h < 0) || (h > 512) || (v < 0) || (v > 512)) {
            *(texture->textdata++) = 0x00;
            i += hstep;
            continue;
          }
          x = h;
          y = v;
          if ((x >> rbg->patternshift) != oldcellx || (y >> rbg->patternshift) != oldcelly) {
            oldcellx = x >> rbg->patternshift;
            oldcelly = y >> rbg->patternshift;

            // Calculate which plane we're dealing with
            planenum = (x >> parameter->ShiftPaneX) + ((y >> parameter->ShiftPaneY) << 2);
            x &= parameter->MskH;
            y &= parameter->MskV;
            info->addr = parameter->PlaneAddrv[planenum];

            // Figure out which page it's on(if plane size is not 1x1)
            info->addr += (((y >> 9) * rbg->pagesize * info->planew) +
              ((x >> 9) * rbg->pagesize) +
              (((y & 511) >> rbg->patternshift) * info->pagewh) +
              ((x & 511) >> rbg->patternshift)) << info->patterndatasize;

            getPatternAddr(info); // Heh, this could be optimized
          }
          break;
        case OVERMODE_REPEAT: {
          h &= (parameter->MaxH - 1);
          v &= (parameter->MaxV - 1);
          x = h;
          y = v;
          if ((x >> rbg->patternshift) != oldcellx || (y >> rbg->patternshift) != oldcelly) {
            oldcellx = x >> rbg->patternshift;
            oldcelly = y >> rbg->patternshift;

            // Calculate which plane we're dealing with
            planenum = (x >> parameter->ShiftPaneX) + ((y >> parameter->ShiftPaneY) << 2);
            x &= parameter->MskH;
            y &= parameter->MskV;
            info->addr = parameter->PlaneAddrv[planenum];

            // Figure out which page it's on(if plane size is not 1x1)
            info->addr += (((y >> 9) * rbg->pagesize * info->planew) +
              ((x >> 9) * rbg->pagesize) +
              (((y & 511) >> rbg->patternshift) * info->pagewh) +
              ((x & 511) >> rbg->patternshift)) << info->patterndatasize;

            getPatternAddr(info); // Heh, this could be optimized
          }
        }
                              break;
        case OVERMODE_SELPATNAME: {
          x = h;
          y = v;
          if ((x >> rbg->patternshift) != oldcellx || (y >> rbg->patternshift) != oldcelly) {
            oldcellx = x >> rbg->patternshift;
            oldcelly = y >> rbg->patternshift;

            if ((h < 0) || (h >= parameter->MaxH) || (v < 0) || (v >= parameter->MaxV)) {
              x &= parameter->MskH;
              y &= parameter->MskV;
              getPatternAddrUsingPatternname(info, parameter->over_pattern_name);
            }
            else {
              planenum = (x >> parameter->ShiftPaneX) + ((y >> parameter->ShiftPaneY) << 2);
              x &= parameter->MskH;
              y &= parameter->MskV;
              info->addr = parameter->PlaneAddrv[planenum];
              // Figure out which page it's on(if plane size is not 1x1)
              info->addr += (((y >> 9) * rbg->pagesize * info->planew) +
                ((x >> 9) * rbg->pagesize) +
                (((y & 511) >> rbg->patternshift) * info->pagewh) +
                ((x & 511) >> rbg->patternshift)) << info->patterndatasize;
              getPatternAddr(info); // Heh, this could be optimized
            }
          }
        }
                                  break;
        }

        // Figure out which pixel in the tile we want
        if (info->patternwh == 1)
        {
          x &= 8 - 1;
          y &= 8 - 1;

          // vertical flip
          if (info->flipfunction & 0x2)
            y = 8 - 1 - y;

          // horizontal flip	
          if (info->flipfunction & 0x1)
            x = 8 - 1 - x;
        }
        else
        {
          if (info->flipfunction)
          {
            y &= 16 - 1;
            if (info->flipfunction & 0x2)
            {
              if (!(y & 8))
                y = 8 - 1 - y + 16;
              else
                y = 16 - 1 - y;
            }
            else if (y & 8)
              y += 8;

            if (info->flipfunction & 0x1)
            {
              if (!(x & 8))
                y += 8;

              x &= 8 - 1;
              x = 8 - 1 - x;
            }
            else if (x & 8)
            {
              y += 8;
              x &= 8 - 1;
            }
            else
              x &= 8 - 1;
          }
          else
          {
            y &= 16 - 1;
            if (y & 8)
              y += 8;
            if (x & 8)
              y += 8;
            x &= 8 - 1;
          }
        }

        // Fetch pixel
        color = Vdp2RotationFetchPixel(info, x, y, 8);
      }

      if (info->LineColorBase != 0 && VDP2_CC_NONE != (info->blendmode & 0x03)) {
        if ((color & 0xFF000000) != 0) {
          color |= 0x8000;
          if (parameter->linecoefenab && parameter->lineaddr != 0xFFFFFFFF && parameter->lineaddr != 0x000000) {
            color |= ((parameter->lineaddr & 0x7F) | 0x80) << 16;
          }
        }
      }

      *(texture->textdata++) = color;
      i += hstep;
    }
    texture->textdata += texture->w;
    j += vstep;
  }
}



void VIDVulkan::genLineinfo(vdp2draw_struct *info)
{
  int bound = 0;
  int i;
  u16 val1, val2;
  int index = 0;
  int lineindex = 0;
  if (info->lineinc == 0 || info->islinescroll == 0) return;

  if (VDPLINE_SY(info->islinescroll)) bound += 0x04;
  if (VDPLINE_SX(info->islinescroll)) bound += 0x04;
  if (VDPLINE_SZ(info->islinescroll)) bound += 0x04;

  for (i = 0; i < vdp2height; i += info->lineinc)
  {
    index = 0;
    if (VDPLINE_SX(info->islinescroll))
    {
      info->lineinfo[lineindex].LineScrollValH = T1ReadWord(Vdp2RamRender, info->linescrolltbl + (i / info->lineinc)*bound);
      if ((info->lineinfo[lineindex].LineScrollValH & 0x400)) info->lineinfo[lineindex].LineScrollValH |= 0xF800; else info->lineinfo[lineindex].LineScrollValH &= 0x07FF;
      index += 4;
    }
    else {
      info->lineinfo[lineindex].LineScrollValH = 0;
    }

    if (VDPLINE_SY(info->islinescroll))
    {
      info->lineinfo[lineindex].LineScrollValV = T1ReadWord(Vdp2RamRender, info->linescrolltbl + (i / info->lineinc)*bound + index);
      if ((info->lineinfo[lineindex].LineScrollValV & 0x400)) info->lineinfo[lineindex].LineScrollValV |= 0xF800; else info->lineinfo[lineindex].LineScrollValV &= 0x07FF;
      index += 4;
    }
    else {
      info->lineinfo[lineindex].LineScrollValV = 0;
    }

    if (VDPLINE_SZ(info->islinescroll))
    {
      val1 = T1ReadWord(Vdp2RamRender, info->linescrolltbl + (i / info->lineinc)*bound + index);
      val2 = T1ReadWord(Vdp2RamRender, info->linescrolltbl + (i / info->lineinc)*bound + index + 2);
      info->lineinfo[lineindex].CoordinateIncH = (((int)((val1) & 0x07) << 8) | (int)((val2) >> 8));
      index += 4;
    }
    else {
      info->lineinfo[lineindex].CoordinateIncH = 0x0100;
    }

    lineindex++;
  }
}

void VIDVulkan::generatePerLineColorCalcuration(vdp2draw_struct * info, int id) {
  int bit = 1 << id;
  int line = 0;
  if (*Vdp2External.perline_alpha_draw & bit) {
    u32 * linebuf;
    int line_shift = 0;
    if (vdp2height > 256) {
      line_shift = 1;
    }
    else {
      line_shift = 0;
    }

    info->blendmode = VDP2_CC_NONE;

    if (perline[id].dynamicBuf == nullptr) {
      perline[id].create(this, 512, 1);
    }
    linebuf = perline[id].dynamicBuf;
    for (line = 0; line < vdp2height; line++) {
      if ((Vdp2LinesRender[line >> line_shift].BGON & bit) == 0x00) {
        linebuf[line] = 0x00;
      }
      else {
        info->enable = 1;
        if (Vdp2LinesRender[line >> line_shift].CCCTL & bit)
        {
          if (fixVdp2Regs->CCCTL & 0x100) { // Add Color
            info->blendmode |= VDP2_CC_ADD;
          }
          else {
            info->blendmode |= VDP2_CC_RATE;
          }

          switch (id) {
          case NBG0:
            linebuf[line] = (((~Vdp2LinesRender[line >> line_shift].CCRNA & 0x1F) << 3) + 0x7) << 24;
            break;
          case NBG1:
            linebuf[line] = (((~Vdp2LinesRender[line >> line_shift].CCRNA & 0x1F00) >> 5) + 0x7) << 24;
            break;
          case NBG2:
            linebuf[line] = (((~Vdp2LinesRender[line >> line_shift].CCRNB & 0x1F) << 3) + 0x7) << 24;
            break;
          case NBG3:
            linebuf[line] = (((~Vdp2LinesRender[line >> line_shift].CCRNB & 0x1F00) >> 5) + 0x7) << 24;
            break;
          case RBG0:
            linebuf[line] = (((~Vdp2LinesRender[line >> line_shift].CCRR & 0x1F) << 3) + 0x7) << 24;
            break;
          }

        }
        else {
          linebuf[line] = 0xFF000000;
        }

        if ((Vdp2LinesRender[line >> line_shift].CLOFEN  & bit) != 0) {
          readVdp2ColorOffset(&Vdp2LinesRender[line >> line_shift], info, bit);
          linebuf[line] |= ((int)(128.0f + (info->cor / 2.0)) & 0xFF) << 0;
          linebuf[line] |= ((int)(128.0f + (info->cog / 2.0)) & 0xFF) << 8;
          linebuf[line] |= ((int)(128.0f + (info->cob / 2.0)) & 0xFF) << 16;
        }
        else {
          linebuf[line] |= 0x00808080;
        }

      }
    }
    info->lineTexture = (u64)(perline[id].imageView);
  }
  else {
    info->lineTexture = 0;
  }

}



void VIDVulkan::drawBitmap(vdp2draw_struct *info, CharTexture *texture)
{
  int i, j;

  switch (info->colornumber)
  {
  case 0: // 4 BPP
    for (i = 0; i < info->cellh; i++)
    {
      if (info->char_bank[info->charaddr >> 17] == 0) {
        for (j = 0; j < info->cellw; j += 4)
        {
          *texture->textdata = 0;
          *texture->textdata++;
          *texture->textdata = 0;
          *texture->textdata++;
          *texture->textdata = 0;
          *texture->textdata++;
          *texture->textdata = 0;
          *texture->textdata++;
          info->charaddr += 2;
        }
      }
      else {
        for (j = 0; j < info->cellw; j += 4)
        {
          getPixel4bpp(info, info->charaddr, texture);
          info->charaddr += 2;
        }
      }
      texture->textdata += texture->w;
    }
    break;
  case 1: // 8 BPP
    for (i = 0; i < info->cellh; i++)
    {
      if (info->char_bank[info->charaddr >> 17] == 0) {
        for (j = 0; j < info->cellw; j += 2)
        {
          *texture->textdata = 0x00000000;
          texture->textdata++;
          *texture->textdata = 0x00000000;
          texture->textdata++;
          info->charaddr += 2;
        }
      }
      else {
        for (j = 0; j < info->cellw; j += 2)
        {
          getPixel8bpp(info, info->charaddr, texture);
          info->charaddr += 2;
        }
      }
      texture->textdata += texture->w;
    }
    break;
  case 2: // 16 BPP(palette)
    for (i = 0; i < info->cellh; i++)
    {
      if (info->char_bank[info->charaddr >> 17] == 0) {
        for (j = 0; j < info->cellw; j++)
        {
          *texture->textdata = 0;
          *texture->textdata++;
          info->charaddr += 2;
        }
      }
      else {
        for (j = 0; j < info->cellw; j++)
        {
          *texture->textdata++ = getPixel16bpp(info, info->charaddr);
          info->charaddr += 2;
        }
      }
      texture->textdata += texture->w;
    }
    break;
  case 3: // 16 BPP(RGB)
    for (i = 0; i < info->cellh; i++)
    {
      if (info->char_bank[info->charaddr >> 17] == 0) {
        for (j = 0; j < info->cellw; j++)
        {
          *texture->textdata = 0;
          *texture->textdata++;
          info->charaddr += 2;
        }
      }
      else {
        for (j = 0; j < info->cellw; j++)
        {
          *texture->textdata++ = getPixel16bppbmp(info, info->charaddr);
          info->charaddr += 2;
        }
      }
      texture->textdata += texture->w;
    }
    break;
  case 4: // 32 BPP
    for (i = 0; i < info->cellh; i++)
    {
      /*
            if (info->char_bank[info->charaddr >> 17] == 0) {
              for (j = 0; j < info->cellw; j++)
              {
                *texture->textdata = 0;
                *texture->textdata++;
                info->charaddr += 4;
              }
            }
            else {
              for (j = 0; j < info->cellw; j++)
              {
                *texture->textdata++ = Vdp2GetPixel32bppbmp(info, info->charaddr);
                info->charaddr += 4;
              }
            }
      */
      for (j = 0; j < info->cellw; j++)
      {
        *texture->textdata++ = getPixel32bppbmp(info, info->charaddr);
        info->charaddr += 4;
      }
      texture->textdata += texture->w;
    }
    break;
  }
}



void VIDVulkan::drawBitmapLineScroll(vdp2draw_struct *info, CharTexture *texture)
{
  VkSplitScope vk_split_scope_(2);
  int i, j;
  int height = vdp2height;

  for (i = 0; i < height; i++)
  {
    int sh, sv;
    u32 baseaddr;
    vdp2Lineinfo * line;
    baseaddr = (u32)info->charaddr;
    line = &(info->lineinfo[i*info->lineinc]);

    if (VDPLINE_SX(info->islinescroll))
      sh = line->LineScrollValH + info->sh;
    else
      sh = info->sh;

    if (VDPLINE_SY(info->islinescroll))
      sv = line->LineScrollValV + info->sv;
    else
      sv = i + info->sv;

    sv &= (info->cellh - 1);
    sh &= (info->cellw - 1);
    if (line->LineScrollValH >= 0 && line->LineScrollValH < sh && sv > 0) {
      sv -= 1;
    }

    switch (info->colornumber) {
    case 0:
      baseaddr += ((sh + sv * (info->cellw >> 2)) << 1);
      if (info->char_bank[baseaddr >> 17] == 0) {
        for (j = 0; j < vdp2width; j += 4)
        {
          *texture->textdata++ = 0;
          *texture->textdata++ = 0;
          *texture->textdata++ = 0;
          *texture->textdata++ = 0;
          baseaddr += 2;
        }
      }
      else {
        for (j = 0; j < vdp2width; j += 4)
        {
          getPixel4bpp(info, baseaddr, texture);
          baseaddr += 2;
        }
      }
      break;
    case 1:
      baseaddr += sh + sv * info->cellw;
      if (info->char_bank[baseaddr >> 17] == 0) {
        for (j = 0; j < vdp2width; j += 2)
        {
          *texture->textdata++ = 0;
          *texture->textdata++ = 0;
          baseaddr += 2;
        }
      }
      else {
        for (j = 0; j < vdp2width; j += 2)
        {
          getPixel8bpp(info, baseaddr, texture);
          baseaddr += 2;
        }
      }
      break;
    case 2:
      baseaddr += ((sh + sv * info->cellw) << 1);
      if (info->char_bank[baseaddr >> 17] == 0) {
        for (j = 0; j < vdp2width; j++)
        {
          *texture->textdata++ = 0;
          baseaddr += 2;
        }
      }
      else {
        for (j = 0; j < vdp2width; j++)
        {
          *texture->textdata++ = getPixel16bpp(info, baseaddr);
          baseaddr += 2;

        }
      }
      break;
    case 3:
      baseaddr += ((sh + sv * info->cellw) << 1);
      if (info->char_bank[baseaddr >> 17] == 0) {
        for (j = 0; j < vdp2width; j++)
        {
          *texture->textdata++ = 0;
          baseaddr += 2;
        }
      }
      else {
        for (j = 0; j < vdp2width; j++)
        {
          *texture->textdata++ = getPixel16bppbmp(info, baseaddr);
          baseaddr += 2;
        }
      }
      break;
    case 4:
      baseaddr += ((sh + sv * info->cellw) << 2);
      if (info->char_bank[baseaddr >> 17] == 0) {
        for (j = 0; j < vdp2width; j++)
        {
          *texture->textdata++ = 0;
          baseaddr += 4;
        }
      }
      else {
        for (j = 0; j < vdp2width; j++)
        {
          //if (info->isverticalscroll){
          //	sv += T1ReadLong(Vdp2RamRender, info->verticalscrolltbl+(j>>3) ) >> 16;
          //}
          *texture->textdata++ = getPixel32bppbmp(info, baseaddr);
          baseaddr += 4;
        }
      }
      break;
    }
    texture->textdata += texture->w;
  }
}

void VIDVulkan::drawBitmapCoordinateInc(vdp2draw_struct *info, CharTexture *texture)
{
  VkSplitScope vk_split_scope_(3);
  u32 color;
  int i, j;

  int incv = 1.0 / info->coordincy*256.0;
  int inch = 1.0 / info->coordincx*256.0;

  int lineinc = 1;
  int linestart = 0;

  int height = vdp2height;
  if ((vdp1_interlace != 0) || (height >= 448)) {
    lineinc = 2;
  }

  if (vdp1_interlace != 0) {
    linestart = vdp1_interlace - 1;
  }

  for (i = linestart; i < height; i += lineinc)
  {
    int sh, sv;
    int v;
    u32 baseaddr;
    vdp2Lineinfo * line;
    baseaddr = (u32)info->charaddr;
    line = &(info->lineinfo[i*info->lineinc]);

    v = (i*incv) >> 8;
    if (VDPLINE_SZ(info->islinescroll))
      inch = line->CoordinateIncH;

    if (inch == 0) inch = 1;

    if (VDPLINE_SX(info->islinescroll))
      sh = info->sh + line->LineScrollValH;
    else
      sh = info->sh;

    if (VDPLINE_SY(info->islinescroll))
      sv = info->sv + line->LineScrollValV;
    else
      sv = v + info->sv;

    //sh &= (info->cellw - 1);
    sv &= (info->cellh - 1);

    switch (info->colornumber) {
    case 0:
      for (j = 0; j < vdp2width; j++)
      {
        u32 h = ((j*inch) >> 8);
        u32 addr = ((sh + h)&(info->cellw - 1) + (sv*info->cellw)) >> 1; // Not confrimed!
        if (addr >= 0x80000) {
          *texture->textdata++ = 0x0000;
        }
        else {
          u8 dot = T1ReadByte(Vdp2RamRender, baseaddr + addr);
          u32 alpha = info->alpha;
          if (!(h & 0x01)) dot >>= 4;
          if (!(dot & 0xF) && info->transparencyenable) *texture->textdata++ = 0x00000000;
          else {
            color = (info->coloroffset + ((info->paladdr << 4) | (dot & 0xF)));
            switch (info->specialcolormode)
            {
            case 1: if (info->specialcolorfunction == 0) { alpha = 0xFF; } break;
            case 2:
              if (info->specialcolorfunction == 0) { alpha = 0xFF; }
              else { if ((info->specialcode & (1 << ((dot & 0xF) >> 1))) == 0) { alpha = 0xFF; } }
              break;
            case 3:
              if (((T2ReadWord(Vdp2ColorRam, (color << 1) & 0xFFF) & 0x8000) == 0)) { alpha = 0xFF; }
              break;
            }
            *texture->textdata++ = color | (alpha << 24);
          }
        }
      }
      break;
    case 1: {

      // Shining force 3 battle sciene
      u32 maxaddr = (info->cellw * info->cellh) + info->cellw;
      for (j = 0; j < vdp2width; j++)
      {
        int h = ((j*inch) >> 8);
        u32 alpha = info->alpha;
        u32 addr = ((sh + h)&(info->cellw - 1)) + sv * info->cellw;
        u8 dot = T1ReadByte(Vdp2RamRender, baseaddr + addr);
        if (!dot && info->transparencyenable) {
          *texture->textdata++ = 0; continue;
        }
        else {
          color = info->coloroffset + ((info->paladdr << 4) | (dot & 0xFF));
          switch (info->specialcolormode)
          {
          case 1: if (info->specialcolorfunction == 0) { alpha = 0xFF; } break;
          case 2:
            if (info->specialcolorfunction == 0) { alpha = 0xFF; }
            else { if ((info->specialcode & (1 << ((dot & 0xF) >> 1))) == 0) { alpha = 0xFF; } }
            break;
          case 3:
            if (((T2ReadWord(Vdp2ColorRam, (color << 1) & 0xFFF) & 0x8000) == 0)) { alpha = 0xFF; }
            break;
          }
        }
        *texture->textdata++ = color | (alpha << 24);
      }
      break;
    }
    case 2:
      //baseaddr += ((sh + sv * info->cellw) << 1);
      for (j = 0; j < vdp2width; j++)
      {
        int h = ((j*inch) >> 8);
        u32 addr = (((sh + h)&(info->cellw - 1)) + sv * info->cellw) << 1;  // Not confrimed
        *texture->textdata++ = getPixel16bpp(info, baseaddr + addr);

      }
      break;
    case 3:
      //baseaddr += ((sh + sv * info->cellw) << 1);
      for (j = 0; j < vdp2width; j++)
      {
        int h = ((j*inch) >> 8);
        u32 addr = (((sh + h)&(info->cellw - 1)) + sv * info->cellw) << 1;  // Not confrimed
        *texture->textdata++ = getPixel16bppbmp(info, baseaddr + addr);
      }
      break;
    case 4:
      //baseaddr += ((sh + sv * info->cellw) << 2);
      for (j = 0; j < vdp2width; j++)
      {
        int h = (j*inch >> 8);
        u32 addr = (((sh + h)&(info->cellw - 1)) + sv * info->cellw) << 2;  // Not confrimed
        *texture->textdata++ = getPixel32bppbmp(info, baseaddr + addr);
      }
      break;
    }
    texture->textdata += texture->w;
  }
}

/* The pixel's position inside the character pattern: the cell selection and the
   flips, exactly as the generic per-pixel map rasteriser applies them.  Both
   per-pixel loops use it, and the probe that compares the run rungs against the
   per-pixel path needs the same rule in one place. */
static inline void VkPlPixelXY(const vdp2draw_struct *info, int charx, int chary, int *px, int *py)
{
  int x = charx;
  int y = chary;

  if (info->patternwh == 1)
  {
    x &= 8 - 1;
    y &= 8 - 1;

    // vertical flip
    if (info->flipfunction & 0x2)
      y = 8 - 1 - y;

    // horizontal flip
    if (info->flipfunction & 0x1)
      x = 8 - 1 - x;
  }
  else
  {
    if (info->flipfunction)
    {
      y &= 16 - 1;
      if (info->flipfunction & 0x2)
      {
        if (!(y & 8))
          y = 8 - 1 - y + 16;
        else
          y = 16 - 1 - y;
      }
      else if (y & 8)
        y += 8;

      if (info->flipfunction & 0x1)
      {
        if (!(x & 8))
          y += 8;

        x &= 8 - 1;
        x = 8 - 1 - x;
      }
      else if (x & 8)
      {
        y += 8;
        x &= 8 - 1;
      }
      else
        x &= 8 - 1;
    }
    else
    {
      y &= 16 - 1;
      if (y & 8)
        y += 8;
      if (x & 8)
        y += 8;
      x &= 8 - 1;
    }
  }

  *px = x;
  *py = y;
}

void VIDVulkan::drawMapPerLineNbg23(vdp2draw_struct *info, CharTexture *texture, int id, int xoffset) {

  int sx; //, sy;
  int mapx, mapy;
  int planex, planey;
  int pagex, pagey;
  int charx, chary;
  int dot_on_planey;
  int dot_on_pagey;
  int dot_on_planex;
  int dot_on_pagex;
  int h, v;
  const int planeh_shift = 9 + (info->planeh - 1);
  const int planew_shift = 9 + (info->planew - 1);
  const int plane_shift = 9;
  const int plane_mask = 0x1FF;
  const int page_shift = 9 - 7 + (64 / info->pagewh);
  const int page_mask = 0x0f >> ((info->pagewh / 32) - 1);

  int preplanex = -1;
  int preplaney = -1;
  int prepagex = -1;
  int prepagey = -1;
  int mapid = 0;
  int premapid = -1;

  info->patternpixelwh = 8 * info->patternwh;
  info->draww = vdp2width;

  int res_shift = 0;
  if (vdp2height >= 448) {
    info->drawh = (vdp2height >> 1);
    res_shift = 1;
  }
  else {
    info->drawh = vdp2height;
    res_shift = 0;
  }

  for (v = 0; v < vdp2height; v += 1) {

    int targetv = 0;
    Vdp2 * regs = Vdp2RestoreRegs(v >> res_shift, Vdp2LinesRender);

    if (id == 2) {
      sx = (regs->SCXN2 & 0x7FF) + xoffset;
      targetv = (regs->SCYN2 & 0x7FF);
    }
    else if (id == 3) {
      sx = (regs->SCXN3 & 0x7FF) + xoffset;
      targetv = (regs->SCYN3 & 0x7FF);
    }
    else {
      LOG("Bad id");
      return;
    }

    // determine which chara shoud be used.
    //mapy   = (v+sy) / (512 * info->planeh);
    mapy = (targetv) >> planeh_shift;
    //int dot_on_planey = (v + sy) - mapy*(512 * info->planeh);
    dot_on_planey = (targetv)-(mapy << planeh_shift);
    mapy = mapy & 0x01;
    //planey = dot_on_planey / 512;
    planey = dot_on_planey >> plane_shift;
    //int dot_on_pagey = dot_on_planey - planey * 512;
    dot_on_pagey = dot_on_planey & plane_mask;
    planey = planey & (info->planeh - 1);
    //pagey = dot_on_pagey / (512 / info->pagewh);
    pagey = dot_on_pagey >> page_shift;
    //chary = dot_on_pagey - pagey*(512 / info->pagewh);
    chary = dot_on_pagey & page_mask;
    if (pagey < 0) pagey = info->pagewh - 1 + pagey;

    for (int j = 0; j < info->draww; j += 1) {

      //mapx = (h + sx) / (512 * info->planew);
      mapx = (j + sx) >> planew_shift;
      //int dot_on_planex = (h + sx) - mapx*(512 * info->planew);
      dot_on_planex = (j + sx) - (mapx << planew_shift);
      mapx = mapx & 0x01;

      mapid = info->mapwh * mapy + mapx;
      if (mapid != premapid) {
        info->PlaneAddr(info, mapid, fixVdp2Regs);
        premapid = mapid;
      }

      //planex = dot_on_planex / 512;
      planex = dot_on_planex >> plane_shift;
      //int dot_on_pagex = dot_on_planex - planex * 512;
      dot_on_pagex = dot_on_planex & plane_mask;
      planex = planex & (info->planew - 1);
      //pagex = dot_on_pagex / (512 / info->pagewh);
      pagex = dot_on_pagex >> page_shift;
      //charx = dot_on_pagex - pagex*(512 / info->pagewh);
      charx = dot_on_pagex & page_mask;
      if (pagex < 0) pagex = info->pagewh - 1 + pagex;

      if (planex != preplanex || pagex != prepagex || planey != preplaney || pagey != prepagey) {
        getPalAndCharAddr(info, planex, pagex, planey, pagey);
        preplanex = planex;
        preplaney = planey;
        prepagex = pagex;
        prepagey = pagey;
      }

      int x, y;
      VkPlPixelXY(info, charx, chary, &x, &y);
      *texture->textdata++ = Vdp2RotationFetchPixel(info, x, y, info->cellw);
    }
    texture->textdata += texture->w;
  }

}


void VIDVulkan::drawMap(vdp2draw_struct *info, CharTexture *texture) {
  VkSplitScope vk_split_scope_(0);
  int lineindex = 0;

  int sx; //, sy;
  int mapx, mapy;
  int planex, planey;
  int pagex, pagey;
  int charx, chary;
  int dot_on_planey;
  int dot_on_pagey;
  int dot_on_planex;
  int dot_on_pagex;
  int h, v;
  int cell_count = 0;

  const int planeh_shift = 9 + (info->planeh - 1);
  const int planew_shift = 9 + (info->planew - 1);
  const int plane_shift = 9;
  const int plane_mask = 0x1FF;
  const int page_shift = 9 - 7 + (64 / info->pagewh);
  const int page_mask = 0x0f >> ((info->pagewh / 32) - 1);

  info->patternpixelwh = 8 * info->patternwh;
  info->draww = (int)((float)vdp2width / info->coordincx);
  info->drawh = (int)((float)vdp2height / info->coordincy);
  info->lineinc = info->patternpixelwh;

  //info->coordincx = 1.0f;

  for (v = -info->patternpixelwh; v < info->drawh + info->patternpixelwh; v += info->patternpixelwh) {
    int targetv = 0;
    sx = info->x;

    if (!info->isverticalscroll) {
      targetv = info->y + v;
      // determine which chara shoud be used.
      //mapy   = (v+sy) / (512 * info->planeh);
      mapy = (targetv) >> planeh_shift;
      //int dot_on_planey = (v + sy) - mapy*(512 * info->planeh);
      dot_on_planey = (targetv)-(mapy << planeh_shift);
      mapy = mapy & 0x01;
      //planey = dot_on_planey / 512;
      planey = dot_on_planey >> plane_shift;
      //int dot_on_pagey = dot_on_planey - planey * 512;
      dot_on_pagey = dot_on_planey & plane_mask;
      planey = planey & (info->planeh - 1);
      //pagey = dot_on_pagey / (512 / info->pagewh);
      pagey = dot_on_pagey >> page_shift;
      //chary = dot_on_pagey - pagey*(512 / info->pagewh);
      chary = dot_on_pagey & page_mask;
      if (pagey < 0) pagey = info->pagewh - 1 + pagey;
    }
    else {
      cell_count = 0;
    }

    for (h = -info->patternpixelwh; h < info->draww + info->patternpixelwh; h += info->patternpixelwh) {

      if (info->isverticalscroll) {
        targetv = info->y + v + (T1ReadLong(Vdp2RamRender, info->verticalscrolltbl + cell_count) >> 16);
        cell_count += info->verticalscrollinc;
        // determine which chara shoud be used.
        //mapy   = (v+sy) / (512 * info->planeh);
        mapy = (targetv) >> planeh_shift;
        //int dot_on_planey = (v + sy) - mapy*(512 * info->planeh);
        dot_on_planey = (targetv)-(mapy << planeh_shift);
        mapy = mapy & 0x01;
        //planey = dot_on_planey / 512;
        planey = dot_on_planey >> plane_shift;
        //int dot_on_pagey = dot_on_planey - planey * 512;
        dot_on_pagey = dot_on_planey & plane_mask;
        planey = planey & (info->planeh - 1);
        //pagey = dot_on_pagey / (512 / info->pagewh);
        pagey = dot_on_pagey >> page_shift;
        //chary = dot_on_pagey - pagey*(512 / info->pagewh);
        chary = dot_on_pagey & page_mask;
        if (pagey < 0) pagey = info->pagewh - 1 + pagey;
      }

      //mapx = (h + sx) / (512 * info->planew);
      mapx = (h + sx) >> planew_shift;
      //int dot_on_planex = (h + sx) - mapx*(512 * info->planew);
      dot_on_planex = (h + sx) - (mapx << planew_shift);
      mapx = mapx & 0x01;
      //planex = dot_on_planex / 512;
      planex = dot_on_planex >> plane_shift;
      //int dot_on_pagex = dot_on_planex - planex * 512;
      dot_on_pagex = dot_on_planex & plane_mask;
      planex = planex & (info->planew - 1);
      //pagex = dot_on_pagex / (512 / info->pagewh);
      pagex = dot_on_pagex >> page_shift;
      //charx = dot_on_pagex - pagex*(512 / info->pagewh);
      charx = dot_on_pagex & page_mask;
      if (pagex < 0) pagex = info->pagewh - 1 + pagex;

      info->PlaneAddr(info, info->mapwh * mapy + mapx, fixVdp2Regs);
      getPalAndCharAddr(info, planex, pagex, planey, pagey);
      drawPattern(info, texture, h - charx, v - chary, 0, 0);

    }

    lineindex++;
  }

}

/* Fast path for the per-line tile raster: a 4/8bpp pattern of 8-pixel cells with
   an aligned character address is read one 32/64-bit word per cell row and
   unpacked by shifting, instead of one byte and one Vdp2RotationFetchPixel call
   per pixel.  The stored value is the same (cram index in the low bits, alpha in
   the top byte), so the image is identical; the GLES renderer uses the same
   trick in its PlWordRun. */
static inline u32 VkPlRead32(u32 a)
{
  u32 w;
  memcpy(&w, Vdp2RamRender + (a & 0x7FFFF), 4);
#ifndef WORDS_BIGENDIAN
  w = __builtin_bswap32(w);
#endif
  return w;
}

static inline u64 VkPlRead64(u32 a)
{
  u64 q;
  memcpy(&q, Vdp2RamRender + (a & 0x7FFFF), 8);
#ifndef WORDS_BIGENDIAN
  q = __builtin_bswap64(q);
#endif
  return q;
}

/* Only these patterns take the word path: special priority mode 2 needs a
   per-pixel cram index (setSpecialPriority), other bpp need more than one byte
   per pixel, and an unaligned charaddr cannot be read as one word. */
static inline bool VkPlWordCase(const vdp2draw_struct *i)
{
  return i->specialprimode != 2 && (i->colornumber == 0 || i->colornumber == 1) &&
         i->cellw == 8 && ((i->charaddr & 0x7) == 0);
}

static inline u32 VkPlColor(u32 dot, u32 co, u32 pl, u32 a24, int te, int scm, int scf, u32 scode)
{
  if (!dot && te) return 0x00000000u;
  {
    const u32 ci = co + (pl | dot);
    u32 a = a24;
    switch (scm) {   /* same as Vdp2RotationFetchPixel */
    case 1: if (scf == 0) a = 0xFFu << 24; break;
    case 2:
      if (scf == 0) a = 0xFFu << 24;
      else if ((scode & (1u << ((dot & 0xF) >> 1))) == 0) a = 0xFFu << 24;
      break;
    case 3: if ((Vdp2ColorRamGetColorRaw(ci) & 0x8000) == 0) a = 0xFFu << 24; break;
    }
    return ci | a;
  }
}

/* One run = pixels charx0 .. charx0+run_len-1 of ONE pattern (state already set
   up by getPalAndCharAddr for this cell), written to out.  Returns the new out. */
static inline u32 *VkPlWordRun(const vdp2draw_struct *info, int charx0, int chary, int run_len, u32 *out)
{
  const int cn = info->colornumber, ff = info->flipfunction, pwh = info->patternwh;
  const u32 ca = info->charaddr, co = (u32)info->coloroffset;
  const u32 pl = info->paladdr << 4, a24 = ((u32)info->alpha) << 24;
  const int te = info->transparencyenable;
  const int scm = info->specialcolormode, scf = info->specialcolorfunction;
  const u32 scode = (u32)info->specialcode;
  int ybasis;   /* row in the cell block, without the horizontal cell selection */
  if (pwh == 1) {
    ybasis = chary & 7;
    if (ff & 0x2) ybasis = 7 - ybasis;
  } else {
    ybasis = chary & 15;
    if (ff & 0x2) ybasis = (ybasis & 8) ? (15 - ybasis) : (7 - ybasis + 16);
    else if (ybasis & 8) ybasis += 8;
  }
  int k = 0;
  while (k < run_len) {
    const int cx = charx0 + k;          /* pixel in the pattern */
    const int xs = cx & 7;              /* start in the cell */
    int n = 8 - xs;
    if (n > run_len - k) n = run_len - k;
    int yy = ybasis;
    if (pwh != 1) {                     /* 2x2 pattern: right/left cell */
      if (ff & 0x1) { if (!(cx & 8)) yy += 8; }
      else if (cx & 8) yy += 8;
    }
    if (cn == 0) {
      u32 w = VkPlRead32(ca + (u32)yy * 4);
      if (ff & 0x1) {                   /* nibble reversal: pixel x <-> 7-x */
        w = __builtin_bswap32(w);
        w = ((w & 0x0F0F0F0Fu) << 4) | ((w >> 4) & 0x0F0F0F0Fu);
      }
      w <<= 4 * xs;
      if (te && (w >> (32 - 4 * n)) == 0) {
        for (int i = 0; i < n; i++) out[i] = 0x00000000u;
        out += n;
      } else {
        if (scm == 0) {
          for (int i = 0; i < n; i++) { const u32 d = w >> 28; *out++ = (d || !te) ? ((co + (pl | d)) | a24) : 0x00000000u; w <<= 4; }
        } else {
          for (int i = 0; i < n; i++) { *out++ = VkPlColor(w >> 28, co, pl, a24, te, scm, scf, scode); w <<= 4; }
        }
      }
    } else {
      u64 q = VkPlRead64(ca + (u32)yy * 8);
      if (ff & 0x1) q = __builtin_bswap64(q);   /* byte reversal: pixel x <-> 7-x */
      q <<= 8 * xs;
      if (te && (q >> (64 - 8 * n)) == 0) {
        for (int i = 0; i < n; i++) out[i] = 0x00000000u;
        out += n;
      } else {
        if (scm == 0) {
          for (int i = 0; i < n; i++) { const u32 d = (u32)(q >> 56); *out++ = (d || !te) ? ((co + (pl | d)) | a24) : 0x00000000u; q <<= 8; }
        } else {
          for (int i = 0; i < n; i++) { *out++ = VkPlColor((u32)(q >> 56), co, pl, a24, te, scm, scf, scode); q <<= 8; }
        }
      }
    }
    k += n;
  }
  return out;
}

/* The rung the GLES renderer has between the word run and the per-pixel fetch
   (vidogl.c, PL_LINE_NEW): with no horizontal zoom, one cell row at a time is
   still read for the whole run, but the pattern state is hoisted out of the
   loop instead of going through Vdp2RotationFetchPixel per pixel.  It covers
   the cases the word run cannot -- a 2x2-cell character (cellw 16) is the one
   that actually happens -- and it is what this port was missing. */
static inline u32 *VkPlMidRun(const vdp2draw_struct *info, int charx0, int chary,
                              int run_len, u32 *out) {
  const int cn = info->colornumber, ff = info->flipfunction, pwh = info->patternwh;
  const u32 cw = info->cellw, ca = info->charaddr, co = (u32)info->coloroffset;
  const u32 pl = info->paladdr << 4, a24 = ((u32)info->alpha) << 24;
  const int te = info->transparencyenable;
  const int scm = info->specialcolormode, scf = info->specialcolorfunction;
  const u32 scode = (u32)info->specialcode;
  for (int k = 0; k < run_len; k++) {
    const int charx = charx0 + k;
    int x = charx;
    int y = chary;
    if (pwh == 1) {
      x &= 7;
      y &= 7;
      if (ff & 0x2) y = 7 - y;
      if (ff & 0x1) x = 7 - x;
    } else {
      if (ff) {
        y &= 15;
        if (ff & 0x2) {
          if (!(y & 8)) y = 7 - y + 16;
          else y = 15 - y;
        } else if (y & 8) {
          y += 8;
        }
        if (ff & 0x1) {
          if (!(x & 8)) y += 8;
          x &= 7;
          x = 7 - x;
        } else if (x & 8) {
          y += 8;
          x &= 7;
        } else {
          x &= 7;
        }
      } else {
        y &= 15;
        if (y & 8) y += 8;
        if (x & 8) y += 8;
        x &= 7;
      }
    }
    u32 dotm;
    if (cn == 0) {
      u32 dot = T1ReadByte(Vdp2RamRender, ((ca + (((y * cw) + x) >> 1)) & 0x7FFFF));
      if (!(x & 0x1)) dot >>= 4;
      dotm = dot & 0xF;
    } else {
      dotm = T1ReadByte(Vdp2RamRender, ((ca + (y * cw) + x) & 0x7FFFF)) & 0xFF;
    }
    if (!dotm && te) {
      *out++ = 0x00000000u;
    } else {
      const u32 ci = co + (pl | dotm);
      u32 a = a24;
      switch (scm) {   /* same as Vdp2RotationFetchPixel */
      case 1: if (scf == 0) a = 0xFFu << 24; break;
      case 2:
        if (scf == 0) a = 0xFFu << 24;
        else if ((scode & (1u << ((dotm & 0xF) >> 1))) == 0) a = 0xFFu << 24;
        break;
      case 3: if ((Vdp2ColorRamGetColorRaw(ci) & 0x8000) == 0) a = 0xFFu << 24; break;
      }
      *out++ = ci | a;
    }
  }
  return out;
}

/* TEMPORARY probe (YAB_VK_MID_CMP=1): two runs' outputs, pixel by pixel. */
static void vk_pl_cmp_pairs(const u32 *a, const u32 *b, int n, const char *tag,
                            int ff, int x0, int y0)
{
  g_cmp_pairs++;
  for (int k = 0; k < n; k++) {
    if (a[k] == b[k]) continue;
    g_cmp_bad++;
    if (g_cmp_logged < 12) {
      g_cmp_logged++;
      LOG_INFO("vkcmp: MISMATCH %s flip=%d x0=%d y0=%d k=%d/%d a=%08x b=%08x",
               tag, ff, x0, y0, k, n, a[k], b[k]);
    }
    return;
  }
}

/* TEMPORARY probe (YAB_VK_MID_CMP=1): the middle rung against the word run on
   8-wide cells, and against the per-pixel path on 2x2-cell characters, over
   every flip, every start column and every run length, on the layer state the
   game is using at that moment.  Real content here never takes the 2x2 branch,
   so that half sweeps the same character data with the 2x2 cell rule. */
static void vk_pl_cmp_sweep(const vdp2draw_struct *base)
{
  vdp2draw_struct alt = *base;
  u32 a[16], b[16];
  static int fault = -1;
  if (fault < 0) {
    const char *e = getenv("YAB_VK_MID_FAULT");
    fault = (e != NULL && e[0] == '1');
  }
  int inject = fault ? 2 : 0;   /* one deliberately wrong pixel per half: the probe must see it */

  g_cmp_sweeps++;
  alt.charaddr &= ~7u;                                  /* the word run needs 8-aligned data */
  alt.specialprimode = 0;

  for (int cn = 0; cn < 2; cn++) {
    alt.colornumber = cn;                     /* 4bpp and 8bpp take different reads */

    alt.patternwh = 1;
    alt.cellw = 8;
    for (int ff = 0; ff < 4; ff++) {
      alt.flipfunction = ff;
      for (int x0 = 0; x0 < 8; x0++)
        for (int n = 1; n <= 8 - x0; n++) {
          VkPlWordRun(&alt, x0, 0, n, a);
          VkPlMidRun(&alt, x0, 0, n, b);
          if (inject) { b[0] ^= 1u; inject--; }
          vk_pl_cmp_pairs(a, b, n, "8x8", ff, x0, 0);
        }
    }

    alt.patternwh = 2;
    alt.cellw = 16;
    for (int ff = 0; ff < 4; ff++) {
      alt.flipfunction = ff;
      for (int y0 = 0; y0 < 16; y0++)
        for (int x0 = 0; x0 < 16; x0++)
          for (int n = 1; n <= 16 - x0; n++) {
            VkPlMidRun(&alt, x0, y0, n, a);
            for (int k = 0; k < n; k++) {
              int px, py;
              VkPlPixelXY(&alt, x0 + k, y0, &px, &py);
              b[k] = Vdp2RotationFetchPixel(&alt, px, py, alt.cellw);
            }
            if (inject) { b[0] ^= 1u; inject--; }
            vk_pl_cmp_pairs(a, b, n, "16x16", ff, x0, y0);
          }
    }
  }
}

void VIDVulkan::drawMapPerLine(vdp2draw_struct *info, CharTexture *texture) {
  VkSplitScope vk_split_scope_(1);

  int lineindex = 0;

  int sx; //, sy;
  int mapx, mapy;
  int planex, planey;
  int pagex, pagey;
  int charx, chary;
  int dot_on_planey;
  int dot_on_pagey;
  int dot_on_planex;
  int dot_on_pagex;
  int h, v;
  const int planeh_shift = 9 + (info->planeh - 1);
  const int planew_shift = 9 + (info->planew - 1);
  const int plane_shift = 9;
  const int plane_mask = 0x1FF;
  const int page_shift = 9 - 7 + (64 / info->pagewh);
  const int page_mask = 0x0f >> ((info->pagewh / 32) - 1);

  int preplanex = -1;
  int preplaney = -1;
  int prepagex = -1;
  int prepagey = -1;
  int mapid = 0;
  int premapid = -1;

  info->patternpixelwh = 8 * info->patternwh;
  info->draww = vdp2width;

  if (vdp2height >= 448)
    info->drawh = (vdp2height >> 1);
  else
    info->drawh = vdp2height;

  const int incv = 1.0 / info->coordincy*256.0;
  const int res_shift = 0;
  //if (vdp2height >= 440) res_shift = 0;

  int linemask = 0;
  switch (info->lineinc) {
  case 1:
    linemask = 0;
    break;
  case 2:
    linemask = 0x01;
    break;
  case 4:
    linemask = 0x03;
    break;
  case 8:
    linemask = 0x07;
    break;
  }


  const int ih_ = InterlaceHalfActive() && vdp2height >= 448;
  for (v = 0; v < vdp2height; v += (ih_ ? 2 : 1)) {  // ToDo: info->coordincy
    if (ih_) lineindex = v / (linemask + 1);   /* line group as with the full step size */

    int targetv = 0;

    if (VDPLINE_SX(info->islinescroll)) {
      sx = info->sh + info->lineinfo[lineindex << res_shift].LineScrollValH;
    }
    else {
      sx = info->sh;
    }

    if (VDPLINE_SY(info->islinescroll)) {
      targetv = info->sv + (v&linemask) + info->lineinfo[lineindex << res_shift].LineScrollValV;
    }
    else {
      targetv = info->sv + ((v*incv) >> 8);
    }

    if (info->isverticalscroll) {
      // this is *wrong*, vertical scroll use a different value per cell
      // info->verticalscrolltbl should be incremented by info->verticalscrollinc
      // each time there's a cell change and reseted at the end of the line...
      // or something like that :)
      targetv += T1ReadLong(Vdp2RamRender, info->verticalscrolltbl) >> 16;
    }

    if (VDPLINE_SZ(info->islinescroll)) {
      info->coordincx = info->lineinfo[lineindex << res_shift].CoordinateIncH / 256.0f;
      if (info->coordincx == 0) {
        info->coordincx = vdp2width;
      }
      else {
        info->coordincx = 1.0f / info->coordincx;
      }
    }

    if (info->coordincx < info->maxzoom) info->coordincx = info->maxzoom;


    // determine which chara shoud be used.
    //mapy   = (v+sy) / (512 * info->planeh);
    mapy = (targetv) >> planeh_shift;
    //int dot_on_planey = (v + sy) - mapy*(512 * info->planeh);
    dot_on_planey = (targetv)-(mapy << planeh_shift);
    mapy = mapy & 0x01;
    //planey = dot_on_planey / 512;
    planey = dot_on_planey >> plane_shift;
    //int dot_on_pagey = dot_on_planey - planey * 512;
    dot_on_pagey = dot_on_planey & plane_mask;
    planey = planey & (info->planeh - 1);
    //pagey = dot_on_pagey / (512 / info->pagewh);
    pagey = dot_on_pagey >> page_shift;
    //chary = dot_on_pagey - pagey*(512 / info->pagewh);
    chary = dot_on_pagey & page_mask;
    if (pagey < 0) pagey = info->pagewh - 1 + pagey;

    int inch = 1.0 / info->coordincx*256.0;

    int pl_word = (inch == 256 && VkPlWordCase(info));
    /* GLES's middle rung (see VkPlMidRun): no horizontal zoom, the word run did
       not apply, no special priority mode 2, palette format. */
    int pl_mid = (inch == 256 && !pl_word && info->specialprimode != 2 &&
                  (info->colornumber == 0 || info->colornumber == 1));
    /* TEMPORARY probe (YAB_VK_MID_FORCE=1): send the lines the word run would
       take through the middle rung, so the port can be run against content that
       never reaches it otherwise.  Both paths compute the same texels. */
    { static int force = -1;
      if (force < 0) { const char *e = getenv("YAB_VK_MID_FORCE"); force = (e != NULL && e[0] == '1'); }
      if (force && pl_word) { pl_word = 0; pl_mid = 1; } }
    if (gp_probe_on()) {
      if (pl_word) g_pl_word_lines++;
      else if (pl_mid) g_pl_mid_lines++;
      else g_pl_pixel_lines++;
      pl_note_mode(info);
    }
    if (pl_word || pl_mid) {
      /* No horizontal zoom: the cell of a pixel stays the same until the next
         cell boundary (8 pixels), so one word read fills the whole run. */
      int j = 0;
      int hx = sx;
      while (j < info->draww) {
        mapx = hx >> planew_shift;
        dot_on_planex = hx - (mapx << planew_shift);
        mapx = mapx & 0x01;

        mapid = info->mapwh * mapy + mapx;
        if (mapid != premapid) {
          info->PlaneAddr(info, mapid, fixVdp2Regs);
          premapid = mapid;
        }

        planex = dot_on_planex >> plane_shift;
        dot_on_pagex = dot_on_planex & plane_mask;
        planex = planex & (info->planew - 1);
        pagex = dot_on_pagex >> page_shift;
        const int charx0 = dot_on_pagex & page_mask;
        if (pagex < 0) pagex = info->pagewh - 1 + pagex;

        if (planex != preplanex || pagex != prepagex || planey != preplaney || pagey != prepagey) {
          getPalAndCharAddr(info, planex, pagex, planey, pagey);
          preplanex = planex;
          preplaney = planey;
          prepagex = pagex;
          prepagey = pagey;
        }

        int run_len = page_mask - charx0 + 1;
        if (run_len > info->draww - j) run_len = info->draww - j;
        if (pl_word) {
          texture->textdata = VkPlWordRun(info, charx0, chary, run_len, texture->textdata);
        } else {
          texture->textdata = VkPlMidRun(info, charx0, chary, run_len, texture->textdata);
        }
        if (pl_cmp_on() && run_len <= 16) {
          /* TEMPORARY probe (YAB_VK_MID_CMP=1): the other rung over the same
             input.  A natural middle-rung line (2x2 cells) has no word run to
             compare against; the sweep covers that case. */
          if (g_cmp_sweep_go) { g_cmp_sweep_go = 0; vk_pl_cmp_sweep(info); }
          u32 alt[16];
          const u32 *made = texture->textdata - run_len;
          int alt_ok = 0;
          if (pl_word) { VkPlMidRun(info, charx0, chary, run_len, alt); alt_ok = 1; }
          else if (VkPlWordCase(info)) { VkPlWordRun(info, charx0, chary, run_len, alt); alt_ok = 1; }
          if (alt_ok)
            vk_pl_cmp_pairs(made, alt, run_len, pl_word ? "run/word" : "run/mid",
                            info->flipfunction, charx0, chary);
        }
        j += run_len;
        hx += run_len;
      }
    }
    else {
      /* pixel-wise: horizontal zoom, 16-wide patterns, other colour depths */
      for (int j = 0; j < info->draww; j += 1) {

        int h = ((j*inch) >> 8);

        //mapx = (h + sx) / (512 * info->planew);
        mapx = (h + sx) >> planew_shift;
        //int dot_on_planex = (h + sx) - mapx*(512 * info->planew);
        dot_on_planex = (h + sx) - (mapx << planew_shift);
        mapx = mapx & 0x01;

        mapid = info->mapwh * mapy + mapx;
        if (mapid != premapid) {
          info->PlaneAddr(info, mapid, fixVdp2Regs);
          premapid = mapid;
        }

        //planex = dot_on_planex / 512;
        planex = dot_on_planex >> plane_shift;
        //int dot_on_pagex = dot_on_planex - planex * 512;
        dot_on_pagex = dot_on_planex & plane_mask;
        planex = planex & (info->planew - 1);
        //pagex = dot_on_pagex / (512 / info->pagewh);
        pagex = dot_on_pagex >> page_shift;
        //charx = dot_on_pagex - pagex*(512 / info->pagewh);
        charx = dot_on_pagex & page_mask;
        if (pagex < 0) pagex = info->pagewh - 1 + pagex;

        if (planex != preplanex || pagex != prepagex || planey != preplaney || pagey != prepagey) {
          getPalAndCharAddr(info, planex, pagex, planey, pagey);
          preplanex = planex;
          preplaney = planey;
          prepagex = pagex;
          prepagey = pagey;
        }

        int x, y;
        VkPlPixelXY(info, charx, chary, &x, &y);
        *texture->textdata++ = Vdp2RotationFetchPixel(info, x, y, info->cellw);
        if (gp_probe_on()) g_pl_pixel_px++;

      }
    }
    if ((v & linemask) == linemask) lineindex++;
    texture->textdata += texture->w;
  }

}


void VIDVulkan::getPatternAddrUsingPatternname(vdp2draw_struct *info, u16 paternname)
{
  u16 tmp = paternname;
  info->specialfunction = (info->supplementdata >> 9) & 0x1;
  info->specialcolorfunction = (info->supplementdata >> 8) & 0x1;

  switch (info->colornumber)
  {
  case 0: // in 16 colors
    info->paladdr = ((tmp & 0xF000) >> 12) | ((info->supplementdata & 0xE0) >> 1);
    break;
  default: // not in 16 colors
    info->paladdr = (tmp & 0x7000) >> 8;
    break;
  }

  switch (info->auxmode)
  {
  case 0:
    info->flipfunction = (tmp & 0xC00) >> 10;

    switch (info->patternwh)
    {
    case 1:
      info->charaddr = (tmp & 0x3FF) | ((info->supplementdata & 0x1F) << 10);
      break;
    case 2:
      info->charaddr = ((tmp & 0x3FF) << 2) | (info->supplementdata & 0x3) | ((info->supplementdata & 0x1C) << 10);
      break;
    }
    break;
  case 1:
    info->flipfunction = 0;

    switch (info->patternwh)
    {
    case 1:
      info->charaddr = (tmp & 0xFFF) | ((info->supplementdata & 0x1C) << 10);
      break;
    case 2:
      info->charaddr = ((tmp & 0xFFF) << 2) | (info->supplementdata & 0x3) | ((info->supplementdata & 0x10) << 10);
      break;
    }
    break;
  }

  if (!(fixVdp2Regs->VRSIZE & 0x8000))
    info->charaddr &= 0x3FFF;

  info->charaddr *= 0x20; // thanks Runik
}


void VIDVulkan::getPatternAddr(vdp2draw_struct *info)
{
  info->addr &= 0x7FFFF;
  switch (info->patterndatasize)
  {
  case 1:
  {
    u16 tmp = T1ReadWord(Vdp2RamRender, info->addr);

    info->addr += 2;
    info->specialfunction = (info->supplementdata >> 9) & 0x1;
    info->specialcolorfunction = (info->supplementdata >> 8) & 0x1;

    switch (info->colornumber)
    {
    case 0: // in 16 colors
      info->paladdr = ((tmp & 0xF000) >> 12) | ((info->supplementdata & 0xE0) >> 1);
      break;
    default: // not in 16 colors
      info->paladdr = (tmp & 0x7000) >> 8;
      break;
    }

    switch (info->auxmode)
    {
    case 0:
      info->flipfunction = (tmp & 0xC00) >> 10;

      switch (info->patternwh)
      {
      case 1:
        info->charaddr = (tmp & 0x3FF) | ((info->supplementdata & 0x1F) << 10);
        break;
      case 2:
        info->charaddr = ((tmp & 0x3FF) << 2) | (info->supplementdata & 0x3) | ((info->supplementdata & 0x1C) << 10);
        break;
      }
      break;
    case 1:
      info->flipfunction = 0;

      switch (info->patternwh)
      {
      case 1:
        info->charaddr = (tmp & 0xFFF) | ((info->supplementdata & 0x1C) << 10);
        break;
      case 2:
        info->charaddr = ((tmp & 0xFFF) << 2) | (info->supplementdata & 0x3) | ((info->supplementdata & 0x10) << 10);
        break;
      }
      break;
    }

    break;
  }
  case 2: {
    u16 tmp1 = T1ReadWord(Vdp2RamRender, (info->addr & 0x7FFFF));
    u16 tmp2 = T1ReadWord(Vdp2RamRender, (info->addr & 0x7FFFF) + 2);
    info->addr += 4;
    info->charaddr = tmp2 & 0x7FFF;
    info->flipfunction = (tmp1 & 0xC000) >> 14;
    switch (info->colornumber) {
    case 0:
      info->paladdr = (tmp1 & 0x7F);
      break;
    default:
      info->paladdr = (tmp1 & 0x70);
      break;
    }
    info->specialfunction = (tmp1 & 0x2000) >> 13;
    info->specialcolorfunction = (tmp1 & 0x1000) >> 12;
    break;
  }
  }

  if (!(fixVdp2Regs->VRSIZE & 0x8000))
    info->charaddr &= 0x3FFF;

  info->charaddr *= 0x20; // thanks Runik
}



void VIDVulkan::getPalAndCharAddr(vdp2draw_struct *info, int planex, int x, int planey, int y)
{
  u32 addr = info->addr +
    (info->pagewh*info->pagewh*info->planew*planey +
      info->pagewh*info->pagewh*planex +
      info->pagewh*y +
      x)*info->patterndatasize * 2;

  switch (info->patterndatasize)
  {
  case 1:
  {
    u16 tmp = T1ReadWord(Vdp2RamRender, addr);

    info->specialfunction = (info->supplementdata >> 9) & 0x1;
    info->specialcolorfunction = (info->supplementdata >> 8) & 0x1;

    switch (info->colornumber)
    {
    case 0: // in 16 colors
      info->paladdr = ((tmp & 0xF000) >> 12) | ((info->supplementdata & 0xE0) >> 1);
      break;
    default: // not in 16 colors
      info->paladdr = (tmp & 0x7000) >> 8;
      break;
    }

    switch (info->auxmode)
    {
    case 0:
      info->flipfunction = (tmp & 0xC00) >> 10;

      switch (info->patternwh)
      {
      case 1:
        info->charaddr = (tmp & 0x3FF) | ((info->supplementdata & 0x1F) << 10);
        break;
      case 2:
        info->charaddr = ((tmp & 0x3FF) << 2) | (info->supplementdata & 0x3) | ((info->supplementdata & 0x1C) << 10);
        break;
      }
      break;
    case 1:
      info->flipfunction = 0;

      switch (info->patternwh)
      {
      case 1:
        info->charaddr = (tmp & 0xFFF) | ((info->supplementdata & 0x1C) << 10);
        break;
      case 2:
        info->charaddr = ((tmp & 0xFFF) << 2) | (info->supplementdata & 0x3) | ((info->supplementdata & 0x10) << 10);
        break;
      }
      break;
    }

    break;
  }
  case 2: {
    u16 tmp1 = T1ReadWord(Vdp2RamRender, addr);
    u16 tmp2 = T1ReadWord(Vdp2RamRender, addr + 2);
    info->charaddr = tmp2 & 0x7FFF;
    info->flipfunction = (tmp1 & 0xC000) >> 14;
    switch (info->colornumber) {
    case 0:
      info->paladdr = (tmp1 & 0x7F);
      break;
    default:
      info->paladdr = (tmp1 & 0x70);
      break;
    }
    info->specialfunction = (tmp1 & 0x2000) >> 13;
    info->specialcolorfunction = (tmp1 & 0x1000) >> 12;
    break;
  }
  }

  if (!(fixVdp2Regs->VRSIZE & 0x8000))
    info->charaddr &= 0x3FFF;

  info->charaddr *= 0x20; // thanks Runik
  if (s_vk_rs_mask_on) {   /* pages of the pattern name and of the cell data */
    const u32 bits = (info->colornumber == 0) ? 4u : (info->colornumber == 1) ? 8u : (info->colornumber == 4) ? 32u : 16u;
    const u32 cb = (u32)(info->patternwh * 8) * (u32)(info->patternwh * 8) * bits / 8u;
    VK_RS_MARK(addr); VK_RS_MARK(addr + info->patterndatasize * 2 - 1);
    VK_RS_MARK(info->charaddr); VK_RS_MARK(info->charaddr + cb - 1);
  }
}

void VIDVulkan::drawPattern(vdp2draw_struct *info, CharTexture *texture, int x, int y, int cx, int cy)
{
  /* Tile cache key: a copy of the GLES formula (vidogl.c, Vdp2DrawPatternPos).  It has to
     stay identical to that one -- this path used to carry a hand-rolled subset that
     lacked the bit depth, linescreen, the special colour mode and the priority, and that
     pushed coloroffset>>8 into bits 32-34, which are part of the alpha field. */
  u64 cacheaddr = (((u64)(info->priority&0xF))<<35) | ((u32)(info->alpha >> 3) << 27) |
    (info->paladdr << 20) | info->charaddr | info->transparencyenable |
    ((info->patternpixelwh >> 4) << 1) |
    ((u64)(info->colornumber & 0x07) << 40) |
    ((u64)(info->linescreen & 0x03) << 43) |
    ((u64)(info->specialcolormode & 0x03) << 45) |
    ((u64)(info->coloroffset & 0x7FF) << 47);

  TextureCache c;
  vdp2draw_struct tile = {};
  int winmode = 0;
  tile.dst = 0;
  tile.uclipmode = 0;
  tile.colornumber = info->colornumber;
  tile.blendmode = info->blendmode;
  tile.linescreen = info->linescreen;
  tile.mosaicxmask = info->mosaicxmask;
  tile.mosaicymask = info->mosaicymask;
  tile.bEnWin0 = info->bEnWin0;
  tile.WindowArea0 = info->WindowArea0;
  tile.bEnWin1 = info->bEnWin1;
  tile.WindowArea1 = info->WindowArea1;
  tile.LogicWin = info->LogicWin;
  tile.lineTexture = info->lineTexture;
  tile.id = info->id;

  tile.cellw = tile.cellh = info->patternpixelwh;
  tile.flipfunction = info->flipfunction;

  tile.cx = cx;
  tile.cy = cy;
  tile.coordincx = info->coordincx;
  tile.coordincy = info->coordincy;

  //if (info->specialprimode == 1)
  //  tile.priority = (info->priority & 0xFFFFFFFE) | info->specialfunction;
  //else
  tile.priority = info->priority;
  if (info->specialprimode == 1) {
    tile.priorityOffset = (int)((info->priority & 0xFFFFFFFE) | info->specialfunction) - (int)info->priority;
  }
  else {
    tile.priorityOffset = 0;
  }

  tile.vertices[0] = x;
  tile.vertices[1] = y;
  tile.vertices[2] = (x + tile.cellw);
  tile.vertices[3] = y;
  tile.vertices[4] = (x + tile.cellh);
  tile.vertices[5] = (y + (float)info->lineinc);
  tile.vertices[6] = x;
  tile.vertices[7] = (y + (float)info->lineinc);

  // Screen culling
  //if (tile.vertices[0] >= vdp2width || tile.vertices[1] >= vdp2height || tile.vertices[2] < 0 || tile.vertices[5] < 0)
  //{
  //	return;
  //}
/*
  if ((info->bEnWin0 != 0 || info->bEnWin1 != 0) && info->coordincx == 1.0f && info->coordincy == 1.0f)
  {                                                 // coordinate inc is not supported yet.
    winmode = Vdp2CheckWindowRange(info, x - cx, y - cy, tile.cellw, info->lineinc);
    if (winmode == 0) // all outside, no need to draw
    {
      return;
    }
  }
*/
  tile.cor = info->cor;
  tile.cog = info->cog;
  tile.cob = info->cob;

  /*
    if (1 == YglIsCached(_Ygl->texture_manager, cacheaddr, &c))
    {
      YglCachedQuadOffset(&tile, &c, cx, cy, info->coordincx, info->coordincy);
      return;
    }

    YglQuadOffset(&tile, texture, &c, cx, cy, info->coordincx, info->coordincy);
    YglCacheAdd(_Ygl->texture_manager, cacheaddr, &c);
  */

  //genQuadVertex(&tile, texture, &c, cx, cy, info->coordincx, info->coordincy,0);


  /* Source range of this tile in VDP2 VRAM, and the character-bank mask it is
     decoded with: both are inputs of the decode that write no VRAM, so the page
     stamps alone cannot see them (same as the GLES path, vidogl.c). */
  {
    const u32 twh = info->patternpixelwh;
    u32 tsrclen;
    switch (info->colornumber) {
    case 0:  tsrclen = (twh * twh) >> 1; break;
    case 1:  tsrclen = twh * twh;        break;
    case 2:
    case 3:  tsrclen = twh * twh * 2;    break;
    default: tsrclen = twh * twh * 4;    break;
    }
    tm->setCharBankMask((u32)(info->char_bank[0] | (info->char_bank[1] << 1) |
                              (info->char_bank[2] << 2) | (info->char_bank[3] << 3)));
    tm->setSource(info->charaddr, tsrclen, 0, 0, YGL_TEXSRC_VDP2);
  }

  if (tm->isCached(cacheaddr, &c)) {
    genPolygon((VdpPipeline**)info->pipeline, &tile, NULL, NULL, &c, 0);
    return;
  }

  genPolygon((VdpPipeline**)info->pipeline, &tile, texture, NULL, &c, 1);
  tm->addCache(cacheaddr, &c);

  switch (info->patternwh)
  {
  case 1:
    drawCell(info, texture);
    break;
  case 2:
    texture->w += 8;
    drawCell(info, texture);
    texture->textdata -= (texture->w + 8) * 8 - 8;
    drawCell(info, texture);
    texture->textdata -= 8;
    drawCell(info, texture);
    texture->textdata -= (texture->w + 8) * 8 - 8;
    drawCell(info, texture);
    break;
  }
}


void VIDVulkan::genQuadVertex(vdp2draw_struct * input, CharTexture * output, YglCache * c, int cx, int cy, float sx, float sy, int cash_flg) {
  unsigned int x, y;
  if (output != NULL) {
    tm->allocate(output, input->cellw, input->cellh, &x, &y);
  }
  else {
    x = c->x;
    y = c->y;
  }
}



void VIDVulkan::drawCell(vdp2draw_struct *info, CharTexture *texture)
{
  int i, j;

  // Access Denied(Wizardry - Llylgamyn Saga)
  if (info->char_bank[info->charaddr >> 17] == 0) {
    for (i = 0; i < info->cellh; i++)
    {
      for (j = 0; j < info->cellw; j++)
      {
        *texture->textdata++ = 0x00000000;
      }
      texture->textdata += texture->w;
    }
    return;
  }

  switch (info->colornumber)
  {
  case 0: // 4 BPP
    for (i = 0; i < info->cellh; i++)
    {
      for (j = 0; j < info->cellw; j += 4)
      {
        getPixel4bpp(info, info->charaddr, texture);
        info->charaddr += 2;
      }
      texture->textdata += texture->w;
    }
    break;
  case 1: // 8 BPP
    for (i = 0; i < info->cellh; i++)
    {
      for (j = 0; j < info->cellw; j += 2)
      {
        getPixel8bpp(info, info->charaddr, texture);
        info->charaddr += 2;
      }
      texture->textdata += texture->w;
    }
    break;
  case 2: // 16 BPP(palette)
    for (i = 0; i < info->cellh; i++)
    {
      for (j = 0; j < info->cellw; j++)
      {
        *texture->textdata++ = getPixel16bpp(info, info->charaddr);
        info->charaddr += 2;
      }
      texture->textdata += texture->w;
    }
    break;
  case 3: // 16 BPP(RGB)
    for (i = 0; i < info->cellh; i++)
    {
      for (j = 0; j < info->cellw; j++)
      {
        *texture->textdata++ = getPixel16bppbmp(info, info->charaddr);
        info->charaddr += 2;
      }
      texture->textdata += texture->w;
    }
    break;
  case 4: // 32 BPP
    for (i = 0; i < info->cellh; i++)
    {
      for (j = 0; j < info->cellw; j++)
      {
        *texture->textdata++ = getPixel32bppbmp(info, info->charaddr);
        info->charaddr += 4;
      }
      texture->textdata += texture->w;
    }
    break;
  }
}


u32 VIDVulkan::getPixel4bpp(vdp2draw_struct *info, u32 addr, CharTexture *texture) {

  u32 cramindex;
  u16 dotw = T1ReadWord(Vdp2RamRender, addr & 0x7FFFF);
  u8 dot;
  u32 alpha = 0xFF;

  alpha = info->alpha;
  dot = (dotw & 0xF000) >> 12;
  if (!(dot & 0xF) && info->transparencyenable) {
    *texture->textdata++ = 0x00000000;
  }
  else {
    cramindex = (info->coloroffset + ((info->paladdr << 4) | (dot & 0xF)));
    setSpecialPriority(info, dot, &cramindex);
    alpha = getAlpha(info, dot, cramindex);
    *texture->textdata++ = cramindex | alpha << 24;
  }

  alpha = info->alpha;
  dot = (dotw & 0xF00) >> 8;
  if (!(dot & 0xF) && info->transparencyenable) {
    *texture->textdata++ = 0x00000000;
  }
  else {
    cramindex = (info->coloroffset + ((info->paladdr << 4) | (dot & 0xF)));
    setSpecialPriority(info, dot, &cramindex);
    alpha = getAlpha(info, dot, cramindex);
    *texture->textdata++ = cramindex | alpha << 24;
  }

  alpha = info->alpha;
  dot = (dotw & 0xF0) >> 4;
  if (!(dot & 0xF) && info->transparencyenable) {
    *texture->textdata++ = 0x00000000;
  }
  else {
    cramindex = (info->coloroffset + ((info->paladdr << 4) | (dot & 0xF)));
    setSpecialPriority(info, dot, &cramindex);
    alpha = getAlpha(info, dot, cramindex);
    *texture->textdata++ = cramindex | alpha << 24;
  }

  alpha = info->alpha;
  dot = (dotw & 0xF);
  if (!(dot & 0xF) && info->transparencyenable) {
    *texture->textdata++ = 0x00000000;
  }
  else {
    cramindex = (info->coloroffset + ((info->paladdr << 4) | (dot & 0xF)));
    setSpecialPriority(info, dot, &cramindex);
    alpha = getAlpha(info, dot, cramindex);
    *texture->textdata++ = cramindex | alpha << 24;
  }
  return 0;
}

u32 VIDVulkan::getPixel8bpp(vdp2draw_struct *info, u32 addr, CharTexture *texture) {

  u32 cramindex;
  u16 dotw = T1ReadWord(Vdp2RamRender, addr & 0x7FFFF);
  u8 dot;
  u32 alpha = info->alpha;

  alpha = info->alpha;
  dot = (dotw & 0xFF00) >> 8;
  if (!(dot & 0xFF) && info->transparencyenable) *texture->textdata++ = 0x00000000;
  else {
    cramindex = info->coloroffset + ((info->paladdr << 4) | (dot & 0xFF));
    setSpecialPriority(info, dot, &cramindex);
    alpha = getAlpha(info, dot, cramindex);
    *texture->textdata++ = cramindex | alpha << 24;
  }
  alpha = info->alpha;
  dot = (dotw & 0xFF);
  if (!(dot & 0xFF) && info->transparencyenable) *texture->textdata++ = 0x00000000;
  else {
    cramindex = info->coloroffset + ((info->paladdr << 4) | (dot & 0xFF));
    setSpecialPriority(info, dot, &cramindex);
    alpha = getAlpha(info, dot, cramindex);
    *texture->textdata++ = cramindex | alpha << 24;
  }
  return 0;
}


u32 VIDVulkan::getPixel16bpp(vdp2draw_struct *info, u32 addr) {
  u32 cramindex;
  u8 alpha = info->alpha;
  u16 dot = T1ReadWord(Vdp2RamRender, addr & 0x7FFFF);
  if ((dot == 0) && info->transparencyenable) return 0x00000000;
  else {
    cramindex = info->coloroffset + dot;
    setSpecialPriority(info, dot, &cramindex);
    alpha = getAlpha(info, dot, cramindex);
    return   cramindex | alpha << 24;
  }
}

u32 VIDVulkan::getPixel16bppbmp(vdp2draw_struct *info, u32 addr) {
  u32 color;
  u16 dot = T1ReadWord(Vdp2RamRender, addr & 0x7FFFF);
  if (!(dot & 0x8000) && info->transparencyenable) color = 0x00000000;
  else color = SAT2YAB1(info->alpha, dot);
  return color;
}

u32 VIDVulkan::getPixel32bppbmp(vdp2draw_struct *info, u32 addr) {
  u32 color;
  u16 dot1, dot2;
  dot1 = T1ReadWord(Vdp2RamRender, addr & 0x7FFFF);
  dot2 = T1ReadWord(Vdp2RamRender, addr + 2 & 0x7FFFF);
  if (!(dot1 & 0x8000) && info->transparencyenable) color = 0x00000000;
  else color = SAT2YAB2(info->alpha, dot1, dot2);
  return color;
}

u32 VIDVulkan::getAlpha(vdp2draw_struct *info, u8 dot, u32 cramindex) {
  u32 alpha = info->alpha;
  const int CCMD = ((fixVdp2Regs->CCCTL >> 8) & 0x01);  // hard/vdp2/hon/p12_14.htm#CCMD_
  const int CCRTMD = ((fixVdp2Regs->CCCTL >> 9) & 0x01); // bit 9: ratio from the second image side
  /* SFCCMD modes 1-3 are defined for the top image only; a non-top image is
     fixed to mode 0.  With CCRTMD=1 the alpha written here is consumed by the
     layer above as the second image's ratio, so the per-dot gates must not
     apply; with CCRTMD=0 it is the layer's own (top image) weight. */
  if (CCMD == 0 && CCRTMD == 0) {  // Calculate Rate mode, ratio on the top image side
    switch (info->specialcolormode)
    {
    case 1: if (info->specialcolorfunction == 0) { alpha = 0xFF; } break;
    case 2:
      if (info->specialcolorfunction == 0) { alpha = 0xFF; }
      else { if ((info->specialcode & (1 << ((dot & 0xF) >> 1))) == 0) { alpha = 0xFF; } }
      break;
    case 3:
      if (((getRawColor(cramindex) & 0x8000) == 0)) { alpha = 0xFF; }
      break;
    }
  }
  else if (CCRTMD == 0) {  // Calculate Add mode, ratio on the top image side
    alpha = 0xFF;
    switch (info->specialcolormode)
    {
    case 1:
      if (info->specialcolorfunction == 0) { alpha = 0x40; }
      break;
    case 2:
      if (info->specialcolorfunction == 0) { alpha = 0x40; }
      else { if ((info->specialcode & (1 << ((dot & 0xF) >> 1))) == 0) { alpha = 0x40; } }
      break;
    case 3:
      if (((getRawColor(cramindex) & 0x8000) == 0)) { alpha = 0x40; }
      break;
    }
  }
  return alpha;
}

//////////////////////////////////////////////////////////////////////////////
u16 VIDVulkan::getRawColor(u32 colorindex) {
  switch (Vdp2Internal.ColorMode)
  {
  case 0:
  case 1:
  {
    colorindex <<= 1;
    return T2ReadWord(Vdp2ColorRam, colorindex & 0xFFF);
  }
  case 2:
  {
    colorindex <<= 2;
    colorindex &= 0xFFF;
    return T2ReadWord(Vdp2ColorRam, colorindex);
  }
  default: break;
  }
  return 0;
}

void DynamicTexture::create(VIDVulkan * vulkan, int texWidth, int texHeight) {

  const VkDevice device = vulkan->getDevice();
  width = texWidth;
  height = texHeight;
  VkDeviceSize imageSize = texWidth * texHeight * 4;

  char * pixels = (char*)malloc(texWidth * texHeight * 4);
  memset(pixels, 0, texWidth * texHeight * 4);

  vulkan->createBuffer(imageSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, stagingBuffer, stagingBufferMemory);

  vkMapMemory(device, stagingBufferMemory, 0, imageSize, 0, (void**)&dynamicBuf);
  memcpy(dynamicBuf, pixels, static_cast<size_t>(imageSize));
  vkUnmapMemory(device, stagingBufferMemory);

  vulkan->createImage(texWidth, texHeight, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_OPTIMAL,
    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, image, memory);
  vulkan->transitionImageLayout(image, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  vulkan->copyBufferToImage(stagingBuffer, image, static_cast<uint32_t>(texWidth), static_cast<uint32_t>(texHeight));
  vulkan->transitionImageLayout(image, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  //vkDestroyBuffer(device, stagingBuffer, nullptr);
  //vkFreeMemory(device, stagingBufferMemory, nullptr);
  free(pixels);
  VkImageViewCreateInfo viewInfo = {};
  viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  viewInfo.image = image;
  viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
  viewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
  viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  viewInfo.subresourceRange.baseMipLevel = 0;
  viewInfo.subresourceRange.levelCount = 1;
  viewInfo.subresourceRange.baseArrayLayer = 0;
  viewInfo.subresourceRange.layerCount = 1;

  if (vkCreateImageView(device, &viewInfo, nullptr, &imageView) != VK_SUCCESS) {
    throw std::runtime_error("failed to create texture image view!");
  }


  VkSamplerCreateInfo samplerInfo = {};
  samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  samplerInfo.magFilter = VK_FILTER_NEAREST;
  samplerInfo.minFilter = VK_FILTER_NEAREST;
  samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
  samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
  samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
  samplerInfo.anisotropyEnable = VK_FALSE;
  //samplerInfo.maxAnisotropy = 16;
  samplerInfo.borderColor = VK_BORDER_COLOR_INT_OPAQUE_BLACK;
  samplerInfo.unnormalizedCoordinates = VK_FALSE;
  samplerInfo.compareEnable = VK_FALSE;
  samplerInfo.compareOp = VK_COMPARE_OP_ALWAYS;
  samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
  samplerInfo.mipLodBias = 0.0f;
  samplerInfo.minLod = 0.0f;
  samplerInfo.maxLod = 0.0f;
  if (vkCreateSampler(device, &samplerInfo, nullptr, &sampler) != VK_SUCCESS) {
    throw std::runtime_error("failed to create texture sampler!");
  }

  vkMapMemory(device, stagingBufferMemory, 0, imageSize, 0, (void**)&dynamicBuf);


}



void VIDVulkan::onUpdateColorRamWord(u32 addr) {
  YabThreadLock(crammutex);
  Vdp2ColorRamUpdated = 1;

  if (cram.dynamicBuf == NULL) {
    YabThreadUnLock(crammutex);
    return;
  }

  switch (Vdp2Internal.ColorMode)
  {
  case 0:
  case 1:
  {
    u16 tmp;
    u8 alpha = 0;
    tmp = T2ReadWord(Vdp2ColorRam, addr);
    if (tmp & 0x8000) alpha = 0xFF;
    cram.dynamicBuf[(addr >> 1) & 0x7FF] = SAT2YAB1(alpha, tmp);
    break;
  }
  case 2:
  {
    u32 tmp1 = T2ReadWord(Vdp2ColorRam, (addr & 0xFFC));
    u32 tmp2 = T2ReadWord(Vdp2ColorRam, (addr & 0xFFC) + 2);
    u8 alpha = 0;
    if (tmp1 & 0x8000) alpha = 0xFF;
    cram.dynamicBuf[(addr >> 2) & 0x7FF] = SAT2YAB2(alpha, tmp1, tmp2);
    break;
  }
  default:
    break;
  }
  YabThreadUnLock(crammutex);

}

void VIDVulkan::updateColorRam(VkCommandBuffer commandBuffer) {
  YabThreadLock(crammutex);
  if (Vdp2ColorRamUpdated) {
    cram.update(this, commandBuffer);
  }
  YabThreadUnLock(crammutex);
}


void DynamicTexture::update(VIDVulkan * vulkan, VkCommandBuffer commandBuffer) {
  vkUnmapMemory(vulkan->getDevice(), stagingBufferMemory);

  VkPipelineStageFlags sourceStage;
  VkPipelineStageFlags destinationStage;

  VkImageLayout oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImageLayout newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

  VkImageMemoryBarrier barrier = {};
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barrier.oldLayout = oldLayout;
  barrier.newLayout = newLayout;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image;
  barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  barrier.subresourceRange.baseMipLevel = 0;
  barrier.subresourceRange.levelCount = 1;
  barrier.subresourceRange.baseArrayLayer = 0;
  barrier.subresourceRange.layerCount = 1;
  barrier.srcAccessMask = 0;
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  sourceStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
  destinationStage = VK_PIPELINE_STAGE_TRANSFER_BIT;

  vkCmdPipelineBarrier(
    commandBuffer,
    sourceStage, destinationStage,
    0,
    0, nullptr,
    0, nullptr,
    1, &barrier
  );

  //------------------------------------------------------------------------
  VkBufferImageCopy region = {};
  region.bufferOffset = 0;
  region.bufferRowLength = 0;
  region.bufferImageHeight = 0;

  region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  region.imageSubresource.mipLevel = 0;
  region.imageSubresource.baseArrayLayer = 0;
  region.imageSubresource.layerCount = 1;

  region.imageOffset = { 0, 0, 0 };
  region.imageExtent = {
    (uint32_t)width,
    (uint32_t)height,
    1
  };
  vkCmdCopyBufferToImage(
    commandBuffer,
    stagingBuffer,
    image,
    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    1,
    &region
  );

  VkImageMemoryBarrier destbarrier = {};
  destbarrier = barrier;
  destbarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  destbarrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  destbarrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  destbarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  destbarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  sourceStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
  destinationStage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;

  vkCmdPipelineBarrier(
    commandBuffer,
    sourceStage, destinationStage,
    0,
    0, nullptr,
    0, nullptr,
    1, &destbarrier
  );
  VkDeviceSize imageSize = width * height * 4;
  vkMapMemory(vulkan->getDevice(), stagingBufferMemory, 0, imageSize, 0, (void**)&dynamicBuf);

}

void VIDVulkan::createFieldResumePass() {

  if (field_resume_pass != VK_NULL_HANDLE) return;

  std::array<VkAttachmentDescription, 2> attachments{};
  attachments[0].format         = _renderer->getWindow()->getColorFormat();
  attachments[0].samples        = VK_SAMPLE_COUNT_1_BIT;
  attachments[0].loadOp         = VK_ATTACHMENT_LOAD_OP_LOAD;
  attachments[0].storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
  attachments[0].stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  /* The window's pass leaves the colour attachment in its own final layout and
     this pass has to start there: a layout it is not actually in is invalid. */
  attachments[0].initialLayout  = _renderer->getWindow()->getColorFinalLayout();
  attachments[0].finalLayout    = _renderer->getWindow()->getColorFinalLayout();

  attachments[1].format         = _renderer->getWindow()->getDepthFormat();
  attachments[1].samples        = VK_SAMPLE_COUNT_1_BIT;
  attachments[1].loadOp         = VK_ATTACHMENT_LOAD_OP_LOAD;
  /* STORE: the layers drawn after the effect test against the depth the earlier
     ones wrote (the VDP2 priority order lives in that attachment). */
  attachments[1].storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
  /* LOAD: the window masks were rasterised into the plane before the effect
     layer stopped the pass, and the layers still to come test them. */
  attachments[1].stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_LOAD;
  attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
  attachments[1].initialLayout  = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  attachments[1].finalLayout    = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

  VkAttachmentReference color_ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
  VkAttachmentReference depth_ref = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };

  VkSubpassDescription subpass{};
  subpass.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
  subpass.colorAttachmentCount    = 1;
  subpass.pColorAttachments       = &color_ref;
  subpass.pDepthStencilAttachment = &depth_ref;

  /* One dependency, the same one the window's pass declares: render pass
     compatibility compares the dependency count and the attachment formats, and
     the pipelines were built against the window's pass. */
  VkSubpassDependency dep{};
  dep.srcSubpass    = VK_SUBPASS_EXTERNAL;
  dep.dstSubpass    = 0;
  dep.srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dep.dstStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dep.srcAccessMask = 0;
  dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

  VkRenderPassCreateInfo info{};
  info.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
  info.attachmentCount = (uint32_t)attachments.size();
  info.pAttachments    = attachments.data();
  info.subpassCount    = 1;
  info.pSubpasses      = &subpass;
  info.dependencyCount = 1;
  info.pDependencies   = &dep;

  VK_CHECK_RESULT(vkCreateRenderPass(getDevice(), &info, nullptr, &field_resume_pass));
}

void VIDVulkan::generateOffscreenPath(int width, int height) {
  VkDevice device = getDevice();
  /* The window's formats, and the window's attachment structure (below): a
     layer keeps the program it was given for the window's pass, so this target
     has to stay compatible with that pass.  A pass with another colour format,
     without the depth reference or with another dependency count is not, and
     every draw into it is invalid usage (VUID-vkCmdDrawIndexed-renderPass-02684). */
  const VkFormat color_format = _renderer->getWindow()->getColorFormat();
  const VkFormat depth_format = _renderer->getWindow()->getDepthFormat();
  VkImageAspectFlags depth_aspects = VK_IMAGE_ASPECT_DEPTH_BIT;
  switch (depth_format) {
  case VK_FORMAT_D16_UNORM_S8_UINT:
  case VK_FORMAT_D24_UNORM_S8_UINT:
  case VK_FORMAT_D32_SFLOAT_S8_UINT:
    depth_aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
    break;
  default:
    break;
  }

  if (offscreenPass.width == width && offscreenPass.height == height) return;

  deleteOfscreenPath();

  offscreenPass.width = width;
  offscreenPass.height = height;

  // Color attachment
  VkImageCreateInfo image = {};
  image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  image.imageType = VK_IMAGE_TYPE_2D;
  image.format = color_format;
  image.extent.width = offscreenPass.width;
  image.extent.height = offscreenPass.height;
  image.extent.depth = 1;
  image.mipLevels = 1;
  image.arrayLayers = 1;
  image.samples = VK_SAMPLE_COUNT_1_BIT;
  image.tiling = VK_IMAGE_TILING_OPTIMAL;
  // The effect pass reads this target back as a texture
  image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

  VkMemoryAllocateInfo memAlloc = {};
  memAlloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;

  VkMemoryRequirements memReqs;

  VK_CHECK_RESULT(vkCreateImage(device, &image, nullptr, &offscreenPass.image));
  vkGetImageMemoryRequirements(device, offscreenPass.image, &memReqs);
  memAlloc.allocationSize = memReqs.size;
  memAlloc.memoryTypeIndex = findMemoryType(memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  VK_CHECK_RESULT(vkAllocateMemory(device, &memAlloc, nullptr, &offscreenPass.mem));
  VK_CHECK_RESULT(vkBindImageMemory(device, offscreenPass.image, offscreenPass.mem, 0));

  VkImageViewCreateInfo colorImageView = {};
  colorImageView.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  colorImageView.viewType = VK_IMAGE_VIEW_TYPE_2D;
  colorImageView.format = color_format;
  colorImageView.subresourceRange = {};
  colorImageView.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  colorImageView.subresourceRange.baseMipLevel = 0;
  colorImageView.subresourceRange.levelCount = 1;
  colorImageView.subresourceRange.baseArrayLayer = 0;
  colorImageView.subresourceRange.layerCount = 1;
  colorImageView.image = offscreenPass.image;
  VK_CHECK_RESULT(vkCreateImageView(device, &colorImageView, nullptr, &offscreenPass.view));


  // Create sampler to sample from the attachment in the fragment shader
  VkSamplerCreateInfo samplerInfo = {};
  samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  samplerInfo.magFilter = VK_FILTER_NEAREST;
  samplerInfo.minFilter = VK_FILTER_NEAREST;
  samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  samplerInfo.addressModeV = samplerInfo.addressModeU;
  samplerInfo.addressModeW = samplerInfo.addressModeU;
  samplerInfo.mipLodBias = 0.0f;
  samplerInfo.maxAnisotropy = 1.0f;
  samplerInfo.minLod = 0.0f;
  samplerInfo.maxLod = 1.0f;
  samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
  VK_CHECK_RESULT(vkCreateSampler(device, &samplerInfo, nullptr, &offscreenPass.sampler));


  // Depth attachment: the window pass tests and writes depth, so a target
  // without it is not compatible with the program the layer was built with.
  VkImageCreateInfo depthImage = {};
  depthImage.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  depthImage.imageType = VK_IMAGE_TYPE_2D;
  depthImage.format = depth_format;
  depthImage.extent.width = offscreenPass.width;
  depthImage.extent.height = offscreenPass.height;
  depthImage.extent.depth = 1;
  depthImage.mipLevels = 1;
  depthImage.arrayLayers = 1;
  depthImage.samples = VK_SAMPLE_COUNT_1_BIT;
  depthImage.tiling = VK_IMAGE_TILING_OPTIMAL;
  depthImage.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

  VK_CHECK_RESULT(vkCreateImage(device, &depthImage, nullptr, &offscreenPass.depthImage));
  vkGetImageMemoryRequirements(device, offscreenPass.depthImage, &memReqs);
  memAlloc.allocationSize = memReqs.size;
  memAlloc.memoryTypeIndex = findMemoryType(memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  VK_CHECK_RESULT(vkAllocateMemory(device, &memAlloc, nullptr, &offscreenPass.depthMem));
  VK_CHECK_RESULT(vkBindImageMemory(device, offscreenPass.depthImage, offscreenPass.depthMem, 0));

  VkImageViewCreateInfo depthImageView = {};
  depthImageView.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  depthImageView.viewType = VK_IMAGE_VIEW_TYPE_2D;
  depthImageView.format = depth_format;
  depthImageView.subresourceRange.aspectMask = depth_aspects;
  depthImageView.subresourceRange.baseMipLevel = 0;
  depthImageView.subresourceRange.levelCount = 1;
  depthImageView.subresourceRange.baseArrayLayer = 0;
  depthImageView.subresourceRange.layerCount = 1;
  depthImageView.image = offscreenPass.depthImage;
  VK_CHECK_RESULT(vkCreateImageView(device, &depthImageView, nullptr, &offscreenPass.depthView));


  /* The window pass's attachment structure, with one difference: this target's
     colour ends in SHADER_READ_ONLY_OPTIMAL because the effect pass samples it
     (layouts are not compared for compatibility).  The caller orders a previous
     sampling of this target before the pass with a barrier, not with a
     dependency: the dependency set is part of what compatibility compares. */
  std::array<VkAttachmentDescription, 2> attchmentDescriptions = {};
  // Color attachment
  attchmentDescriptions[0].format = color_format;
  attchmentDescriptions[0].samples = VK_SAMPLE_COUNT_1_BIT;
  attchmentDescriptions[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  attchmentDescriptions[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  attchmentDescriptions[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  attchmentDescriptions[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  attchmentDescriptions[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  attchmentDescriptions[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  // Depth attachment
  attchmentDescriptions[1].format = depth_format;
  attchmentDescriptions[1].samples = VK_SAMPLE_COUNT_1_BIT;
  /* CLEAR, not LOAD: the layer is drawn on its own, and 0.0 is the value the
     field starts from (the depth test is greater-or-equal, so a fresh 0 lets
     every fragment through, which is what the GLES tmp buffer does by having no
     depth attachment at all).  Nothing reads this depth afterwards. */
  attchmentDescriptions[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  attchmentDescriptions[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  attchmentDescriptions[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  attchmentDescriptions[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  attchmentDescriptions[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  attchmentDescriptions[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

  VkAttachmentReference colorReference = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
  VkAttachmentReference depthReference = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };

  VkSubpassDescription subpassDescription = {};
  subpassDescription.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  subpassDescription.colorAttachmentCount = 1;
  subpassDescription.pColorAttachments = &colorReference;
  subpassDescription.pDepthStencilAttachment = &depthReference;

  /* One dependency, the one the window pass declares: compatibility compares
     the dependency count and the corresponding src/dst subpasses, so a
     different set would make every program built for the window pass illegal
     here. */
  VkSubpassDependency dependency = {};
  dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
  dependency.dstSubpass = 0;
  dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dependency.srcAccessMask = 0;
  dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

  // Create the actual renderpass
  VkRenderPassCreateInfo renderPassInfo = {};
  renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
  renderPassInfo.attachmentCount = static_cast<uint32_t>(attchmentDescriptions.size());
  renderPassInfo.pAttachments = attchmentDescriptions.data();
  renderPassInfo.subpassCount = 1;
  renderPassInfo.pSubpasses = &subpassDescription;
  renderPassInfo.dependencyCount = 1;
  renderPassInfo.pDependencies = &dependency;

  VK_CHECK_RESULT(vkCreateRenderPass(device, &renderPassInfo, nullptr, &offscreenPass.renderPass));

  VkImageView attachments[2];
  attachments[0] = offscreenPass.view;
  attachments[1] = offscreenPass.depthView;

  VkFramebufferCreateInfo fbufCreateInfo = {};
  fbufCreateInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
  fbufCreateInfo.renderPass = offscreenPass.renderPass;
  fbufCreateInfo.attachmentCount = 2;
  fbufCreateInfo.pAttachments = attachments;
  fbufCreateInfo.width = offscreenPass.width;
  fbufCreateInfo.height = offscreenPass.height;
  fbufCreateInfo.layers = 1;
  VK_CHECK_RESULT(vkCreateFramebuffer(device, &fbufCreateInfo, nullptr, &offscreenPass.frameBuffer));

  // Fill a descriptor for later use in a descriptor set
  offscreenPass.descriptor.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  offscreenPass.descriptor.imageView = offscreenPass.view;
  offscreenPass.descriptor.sampler = offscreenPass.sampler;


}

void VIDVulkan::generateOffscreenRenderer() {
  std::vector<Vertex> vertices;
  std::vector<uint16_t> indices;

  Vertex a(glm::vec4(-1.0f, -1.0f, 0.0f, 1.0f), glm::vec4(0.0f, 0.0f, 0.0f, 0.0f), glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
  vertices.push_back(a);
  Vertex b(glm::vec4(1.0f, -1.0f, 0.0f, 1.0f), glm::vec4(0.0f, 0.0f, 0.0f, 0.0f), glm::vec4(1.0f, 0.0f, 0.0f, 1.0f));
  vertices.push_back(b);
  Vertex c(glm::vec4(1.0f, 1.0f, 0.0f, 1.0f), glm::vec4(0.0f, 0.0f, 0.0f, 0.0f), glm::vec4(1.0f, 1.0f, 0.0f, 1.0f));
  vertices.push_back(c);
  Vertex d(glm::vec4(-1.0f, 1.0f, 0.0f, 1.0f), glm::vec4(0.0f, 0.0f, 0.0f, 0.0f), glm::vec4(0.0f, 1.0f, 0.0f, 1.0f));
  vertices.push_back(d);

  indices.push_back(0);
  indices.push_back(1);
  indices.push_back(2);
  indices.push_back(2);
  indices.push_back(3);
  indices.push_back(0);


  const VkDevice device = getDevice();

  // VertexBuffer
  VkDeviceSize bufferSize = sizeof(vertices[0]) * vertices.size();

  VkBuffer stagingBuffer;
  VkDeviceMemory stagingBufferMemory;
  createBuffer(bufferSize,
    VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
    stagingBuffer, stagingBufferMemory);

  void* data;
  vkMapMemory(device, stagingBufferMemory, 0, bufferSize, 0, &data);
  memcpy(data, vertices.data(), (size_t)bufferSize);
  vkUnmapMemory(device, stagingBufferMemory);

  createBuffer(bufferSize,
    VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
    offscreenRenderer.vertexBuffer, offscreenRenderer.vertexBufferMemory);

  copyBuffer(stagingBuffer, offscreenRenderer.vertexBuffer, bufferSize);

  vkDestroyBuffer(device, stagingBuffer, nullptr);
  vkFreeMemory(device, stagingBufferMemory, nullptr);


  // IndexBuffer
  bufferSize = sizeof(indices[0]) * indices.size();

  createBuffer(bufferSize,
    VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
    stagingBuffer,
    stagingBufferMemory);

  vkMapMemory(device, stagingBufferMemory, 0, bufferSize, 0, &data);
  memcpy(data, indices.data(), (size_t)bufferSize);
  vkUnmapMemory(device, stagingBufferMemory);

  createBuffer(bufferSize,
    VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, offscreenRenderer.indexBuffer, offscreenRenderer.indexBufferMemory);

  copyBuffer(stagingBuffer, offscreenRenderer.indexBuffer, bufferSize);

  vkDestroyBuffer(device, stagingBuffer, nullptr);
  vkFreeMemory(device, stagingBufferMemory, nullptr);

  for (int b = 0; b < BLIT_BLEND_COUNT; b++) {
    offscreenRenderer.mosaic[b] = new VdpPipelineMosaic(this, tm, vm, (BlitBlend)b);
    offscreenRenderer.mosaic[b]->setRenderPass(_renderer->getWindow()->GetVulkanRenderPass());
    offscreenRenderer.mosaic[b]->createGraphicsPipeline();
  }

  offscreenRenderer.perline = new VdpPipelinePerLine(this, tm, vm);
  offscreenRenderer.perline->setRenderPass(_renderer->getWindow()->GetVulkanRenderPass());
  offscreenRenderer.perline->createGraphicsPipeline();

  offscreenRenderer.perlineDestination = new VdpPipelinePerLineDst(this, tm, vm);
  offscreenRenderer.perlineDestination->setRenderPass(_renderer->getWindow()->GetVulkanRenderPass());
  offscreenRenderer.perlineDestination->createGraphicsPipeline();

  for (int b = 0; b < BLIT_BLEND_COUNT; b++) {
    offscreenRenderer.blur[b] = new VdpPipelineBlur(this, tm, vm, (BlitBlend)b);
    offscreenRenderer.blur[b]->setRenderPass(_renderer->getWindow()->GetVulkanRenderPass());
    offscreenRenderer.blur[b]->createGraphicsPipeline();
  }

}

void VIDVulkan::deleteOfscreenPath() {
  VkDevice device = getDevice();
  if (offscreenPass.frameBuffer == VK_NULL_HANDLE) return;
  vkDestroyFramebuffer(device, offscreenPass.frameBuffer, nullptr);
  offscreenPass.frameBuffer = VK_NULL_HANDLE;
  vkDestroyRenderPass(device, offscreenPass.renderPass, nullptr);
  offscreenPass.renderPass = VK_NULL_HANDLE;
  vkDestroySampler(device, offscreenPass.sampler, nullptr);
  offscreenPass.sampler = VK_NULL_HANDLE;
  vkDestroyImageView(device, offscreenPass.view, nullptr);
  offscreenPass.view = VK_NULL_HANDLE;
  vkDestroyImageView(device, offscreenPass.depthView, nullptr);
  offscreenPass.depthView = VK_NULL_HANDLE;
  vkDestroyImage(device, offscreenPass.image, nullptr);
  offscreenPass.image = VK_NULL_HANDLE;
  vkDestroyImage(device, offscreenPass.depthImage, nullptr);
  offscreenPass.depthImage = VK_NULL_HANDLE;
  vkFreeMemory(device, offscreenPass.mem, nullptr);
  offscreenPass.mem = VK_NULL_HANDLE;
  vkFreeMemory(device, offscreenPass.depthMem, nullptr);
  offscreenPass.depthMem = VK_NULL_HANDLE;
}


/* Binds the program, its descriptor set and the polygon buffers, then draws.
   The caller owns the UBO and the descriptor update, so the layer programs and
   the effect blits share this. */
void VIDVulkan::bindAndDraw(VkCommandBuffer commandBuffer, VdpPipeline * p, int windowTest) {
  if (p->getVertexCount() == 0) return;
  if (vk_area_on()) {
    g_vk_area.draws += 1.0;
    const Vertex * v = p->vertexData();
    const size_t n = p->getVertexCount();
    for (size_t q = 0; q + 3 < n; q += 4) {
      float x0 = v[q].pos.x, x1 = x0, y0 = v[q].pos.y, y1 = y0;
      for (int k = 1; k < 4; k++) {
        const float x = v[q + k].pos.x, y = v[q + k].pos.y;
        if (x < x0) x0 = x; if (x > x1) x1 = x;
        if (y < y0) y0 = y; if (y > y1) y1 = y;
      }
      g_vk_area.quads += 1.0;
      { const double a = (double)(x1 - x0) * (double)(y1 - y0);
        g_vk_area.area += a;
        const int id = (int)p->prgid;
        int lay = p->probeLayer;
        if (lay < 0 || lay > 7) lay = 7;
        if (id >= 0 && id < 256) g_vk_area.byid[id] += a;
        if (id >= 0 && id < 256) g_vk_area.byidL[lay][id] += a; }
    }
  }
  vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
    p->getPipelineLayout(), 0, 1, &p->_descriptorSet, 0, nullptr);

  vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
    p->getGraphicsPipeline(VK_NULL_HANDLE, windowTest));

  VkBuffer vertexBuffers[] = { vm->getVertexBuffer(p->vectexBlock) };
  VkDeviceSize offsets[] = { p->vertexOffset };

  vkCmdBindVertexBuffers(commandBuffer, 0, 1, vertexBuffers, offsets);

  uint32_t quads = p->getQuadCount();
  vkCmdBindIndexBuffer(commandBuffer, vm->getQuadIndexBuffer(quads), 0, VK_INDEX_TYPE_UINT16);

  vkCmdDrawIndexed(commandBuffer, quads * 6, 1, 0, 0, 0);
}

/* One layer that needs an effect, drawn the way GLES draws it: the layer on its
   own into the offscreen target (Ygl_useTmpBuffer clears it and rebinds the
   viewport), then the effect quad over the field (Ygl_cleanup* rebinds the
   target framebuffer and calls YglBlit*).

   Vulkan has no glBindFramebuffer, so leaving and re-entering the field costs a
   render pass each way; the pass that resumes the field is field_resume_pass,
   which is compatible with the window's pass because the programs were built
   for that one. */
void VIDVulkan::drawLayerWithEffect(VkCommandBuffer commandBuffer, VdpPipeline * layer,
                                    const UniformBufferObject & ubo, float layer_depth,
                                    int window_test,
                                    bool is_destination_alpha, const VkRect2D & render_area,
                                    const VkViewport & viewport, const VkRect2D & scissor) {
  /* The pass that resumes the field is built from the window's formats, on the
     first effect layer of the run. */
  if (field_resume_pass == VK_NULL_HANDLE) {
    createFieldResumePass();
  }
  if (vk_area_on()) g_vk_area.effects += 1.0;

  vkCmdEndRenderPass(commandBuffer);
  {
    /* The target may have been sampled by the previous effect's blit in this
       same command buffer.  The pass below only carries the window pass's
       single dependency (compatibility compares that set), so this barrier is
       what keeps the old reads ahead of the new writes. */
    VkMemoryBarrier barrier = {};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    vkCmdPipelineBarrier(commandBuffer,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         0, 1, &barrier, 0, nullptr, 0, nullptr);
  }

  std::array<VkClearValue, 2> clear_values = {};
  clear_values[0].color.float32[0] = 0.0f;
  clear_values[0].color.float32[1] = 0.0f;
  clear_values[0].color.float32[2] = 0.0f;
  clear_values[0].color.float32[3] = 0.0f;
  clear_values[1].depthStencil.depth = 0.0f;
  clear_values[1].depthStencil.stencil = 0;

  VkRenderPassBeginInfo effect_begin = {};
  effect_begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
  effect_begin.renderPass = offscreenPass.renderPass;
  effect_begin.framebuffer = offscreenPass.frameBuffer;
  effect_begin.renderArea.extent.width = offscreenPass.width;
  effect_begin.renderArea.extent.height = offscreenPass.height;
  effect_begin.clearValueCount = (uint32_t)clear_values.size();
  effect_begin.pClearValues = clear_values.data();
  vkCmdBeginRenderPass(commandBuffer, &effect_begin, VK_SUBPASS_CONTENTS_INLINE);
  if (vk_area_on()) g_vk_area.passes += 1.0;

  {
    VkViewport effect_viewport = {};
    effect_viewport.width = offscreenPass.width;
    effect_viewport.height = offscreenPass.height;
    effect_viewport.x = 0;
    effect_viewport.y = 0;
    effect_viewport.minDepth = 0.0f;
    effect_viewport.maxDepth = 1.0f;
    vkCmdSetViewport(commandBuffer, 0, 1, &effect_viewport);

    VkRect2D effect_scissor = {};
    effect_scissor.extent.width = offscreenPass.width;
    effect_scissor.extent.height = offscreenPass.height;
    effect_scissor.offset.x = 0;
    effect_scissor.offset.y = 0;
    vkCmdSetScissor(commandBuffer, 0, 1, &effect_scissor);
  }

  /* The layer is drawn as it is, except that the per-line pass takes it without
     blending (GLES zeroes blendmode in Ygl_uniformPerLineAlpha, the colour
     calculation happens in the blit).  No window test here: GLES enables
     GL_STENCIL_TEST for the layer but this target has no window mask in its
     stencil plane, and the mask belongs to the field, where the layer no longer
     is -- the blit below carries the test instead. */
  UniformBufferObject layer_ubo = ubo;
  if (layer->effect == VdpPipeline::LAYER_EFFECT_PER_LINE) {
    layer_ubo.blendmode = 0;
  }
  layer->setUBO(&layer_ubo, sizeof(layer_ubo));
  layer->updateDescriptorSets();
  bindAndDraw(commandBuffer, layer, VDP_WINDOW_TEST_NONE);

  vkCmdEndRenderPass(commandBuffer);

  {
    /* The target's colour is read by the blit below, and the pass declares no
       write-to-read dependency of its own. */
    VkMemoryBarrier barrier = {};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(commandBuffer,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 1, &barrier, 0, nullptr, 0, nullptr);
  }

  VkRenderPassBeginInfo resume_begin = {};
  resume_begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
  resume_begin.renderPass = field_resume_pass;
  resume_begin.framebuffer = _renderer->getWindow()->GetVulkanActiveFramebuffer();
  resume_begin.renderArea = render_area;
  /* loadOp = LOAD for both attachments: a clear value would be ignored, and the
     count has to match the CLEAR attachments (there are none). */
  resume_begin.clearValueCount = 0;
  resume_begin.pClearValues = nullptr;
  vkCmdBeginRenderPass(commandBuffer, &resume_begin, VK_SUBPASS_CONTENTS_INLINE);
  if (vk_area_on()) g_vk_area.passes += 1.0;
  /* The pass does not touch the dynamic viewport/scissor; the offscreen pass
     left them at the target's size. */
  vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
  vkCmdSetScissor(commandBuffer, 0, 1, &scissor);

  UniformBufferObject blit_ubo = ubo;
  /* Ygl_cleanupMosaic and Ygl_cleanupBlur never test a window, so their blit is
     not cut by the layer's mask.  Ygl_cleanupPerLineAlpha is the exception: it
     calls YglSetupWindow() before YglBlitPerLineAlpha, and that runs against the
     field, which does have a stencil buffer. */
  const int blit_window_test =
      (layer->effect == VdpPipeline::LAYER_EFFECT_PER_LINE) ? window_test
                                                           : VDP_WINDOW_TEST_NONE;
  blit_ubo.u_tw = (float)vdp2width;
  blit_ubo.u_th = (float)vdp2height;
  /* The model translation is applied in clip space (mvp = model * proj), so a
     layer group sits at 0.1 * i and the effect quad has to sit there too: the
     layers drawn after it compare against this depth. */
  blit_ubo.vheight = layer_depth;

  /* GLES's blit inherits the layer draw's state, and YglCleanUpWindow (run after
     the draw when the layer has a window mask) ends with a bare
     glEnable(GL_BLEND): that is why the blit blends even for a layer drawn with
     blending off, with the factors of the last draw that set any. */
  const bool cleanup_runs = layer->bwin0 || layer->bwin1 ||
      (layer->blendmode != VDP2_CC_NONE &&
       (((Vdp2Regs->WCTLD >> 9) & 1) || ((Vdp2Regs->WCTLD >> 11) & 1)));
  BlitBlend blit_blend;
  if (layer->blendmode == VDP2_CC_ADD) {
    blit_blend = is_destination_alpha ? BLIT_BLEND_ADD_ONE : BLIT_BLEND_ADD_SRC;
  }
  else if (is_destination_alpha && layer->blendmode == VDP2_CC_RATE) {
    blit_blend = BLIT_BLEND_DST;
  }
  else if (cleanup_runs || layer->blendmode != VDP2_CC_NONE) {
    blit_blend = BLIT_BLEND_SRC;
  }
  else {
    blit_blend = BLIT_BLEND_NONE;
  }

  VdpPipeline * blit = nullptr;
  switch (layer->effect) {
  case VdpPipeline::LAYER_EFFECT_MOSAIC:
    blit_ubo.u_mosaic_x = layer->mosaic[0];
    blit_ubo.u_mosaic_y = layer->mosaic[1];
    blit = offscreenRenderer.mosaic[blit_blend];
    break;
  case VdpPipeline::LAYER_EFFECT_PER_LINE:
    blit_ubo.u_specialColorFunc = layer->specialcolormode;
    blit = is_destination_alpha ? offscreenRenderer.perlineDestination
                                : offscreenRenderer.perline;
    break;
  case VdpPipeline::LAYER_EFFECT_BLUR:
    blit = offscreenRenderer.blur[blit_blend];
    break;
  default:
    break;
  }

  blit->setUBO(&blit_ubo, sizeof(blit_ubo));
  blit->setSampler(VdpPipeline::bindIdTexture, offscreenPass.view, offscreenPass.sampler);
  blit->setSampler(VdpPipeline::bindIdLine, layer->lineTexture, offscreenPass.sampler);
  blit->updateDescriptorSets();

  vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
    blit->getPipelineLayout(), 0, 1, &blit->_descriptorSet, 0, nullptr);
  vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
    blit->getGraphicsPipeline(VK_NULL_HANDLE, blit_window_test));

  VkBuffer vertexBuffers[] = { offscreenRenderer.vertexBuffer };
  VkDeviceSize offsets[] = { 0 };
  vkCmdBindVertexBuffers(commandBuffer, 0, 1, vertexBuffers, offsets);
  vkCmdBindIndexBuffer(commandBuffer, offscreenRenderer.indexBuffer, 0, VK_INDEX_TYPE_UINT16);
  vkCmdDrawIndexed(commandBuffer, 6, 1, 0, 0, 0);
}

void VIDVulkan::generateSubRenderTarget(int width, int height) {

  VkDevice device = getDevice();
  VkPhysicalDevice physicalDevice = getPhysicalDevice();

  subRenderTarget.width = width;
  subRenderTarget.height = height;

  // Find a suitable depth format
  VkFormat fbDepthFormat;
  VkBool32 validDepthFormat = vks::tools::getSupportedDepthFormat(physicalDevice, &fbDepthFormat);
  assert(validDepthFormat);

  // Color attachment
  VkImageCreateInfo image = vks::initializers::imageCreateInfo();
  image.imageType = VK_IMAGE_TYPE_2D;
  image.format = VK_FORMAT_R8G8B8A8_UNORM;
  image.extent.width = subRenderTarget.width;
  image.extent.height = subRenderTarget.height;
  image.extent.depth = 1;
  image.mipLevels = 1;
  image.arrayLayers = 1;
  image.samples = VK_SAMPLE_COUNT_1_BIT;
  image.tiling = VK_IMAGE_TILING_OPTIMAL;
  // We will sample directly from the color attachment
  image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

  VkMemoryAllocateInfo memAlloc = vks::initializers::memoryAllocateInfo();
  VkMemoryRequirements memReqs;

  VK_CHECK_RESULT(vkCreateImage(device, &image, nullptr, &subRenderTarget.color.image));
  vkGetImageMemoryRequirements(device, subRenderTarget.color.image, &memReqs);
  memAlloc.allocationSize = memReqs.size;
  memAlloc.memoryTypeIndex = findMemoryType(memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

  VK_CHECK_RESULT(vkAllocateMemory(device, &memAlloc, nullptr, &subRenderTarget.color.mem));
  VK_CHECK_RESULT(vkBindImageMemory(device, subRenderTarget.color.image, subRenderTarget.color.mem, 0));

  VkImageViewCreateInfo colorImageView = vks::initializers::imageViewCreateInfo();
  colorImageView.viewType = VK_IMAGE_VIEW_TYPE_2D;
  colorImageView.format = VK_FORMAT_R8G8B8A8_UNORM;
  colorImageView.subresourceRange = {};
  colorImageView.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  colorImageView.subresourceRange.baseMipLevel = 0;
  colorImageView.subresourceRange.levelCount = 1;
  colorImageView.subresourceRange.baseArrayLayer = 0;
  colorImageView.subresourceRange.layerCount = 1;
  colorImageView.image = subRenderTarget.color.image;
  VK_CHECK_RESULT(vkCreateImageView(device, &colorImageView, nullptr, &subRenderTarget.color.view));


  // Create sampler to sample from the attachment in the fragment shader
  VkSamplerCreateInfo samplerInfo = vks::initializers::samplerCreateInfo();
  samplerInfo.magFilter = VK_FILTER_NEAREST;
  samplerInfo.minFilter = VK_FILTER_NEAREST;
  samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  samplerInfo.addressModeV = samplerInfo.addressModeU;
  samplerInfo.addressModeW = samplerInfo.addressModeU;
  samplerInfo.mipLodBias = 0.0f;
  samplerInfo.maxAnisotropy = 1.0f;
  samplerInfo.minLod = 0.0f;
  samplerInfo.maxLod = 1.0f;
  samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
  VK_CHECK_RESULT(vkCreateSampler(device, &samplerInfo, nullptr, &subRenderTarget.sampler));

  // Depth stencil attachment
  image.format = fbDepthFormat;
  image.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

  VK_CHECK_RESULT(vkCreateImage(device, &image, nullptr, &subRenderTarget.depth.image));
  vkGetImageMemoryRequirements(device, subRenderTarget.depth.image, &memReqs);
  memAlloc.allocationSize = memReqs.size;
  memAlloc.memoryTypeIndex = findMemoryType(memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  VK_CHECK_RESULT(vkAllocateMemory(device, &memAlloc, nullptr, &subRenderTarget.depth.mem));
  VK_CHECK_RESULT(vkBindImageMemory(device, subRenderTarget.depth.image, subRenderTarget.depth.mem, 0));

  VkImageViewCreateInfo depthStencilView = vks::initializers::imageViewCreateInfo();
  depthStencilView.viewType = VK_IMAGE_VIEW_TYPE_2D;
  depthStencilView.format = fbDepthFormat;
  depthStencilView.flags = 0;
  depthStencilView.subresourceRange = {};
  depthStencilView.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
  depthStencilView.subresourceRange.baseMipLevel = 0;
  depthStencilView.subresourceRange.levelCount = 1;
  depthStencilView.subresourceRange.baseArrayLayer = 0;
  depthStencilView.subresourceRange.layerCount = 1;
  depthStencilView.image = subRenderTarget.depth.image;
  VK_CHECK_RESULT(vkCreateImageView(device, &depthStencilView, nullptr, &subRenderTarget.depth.view));

  // Create a separate render pass for the offscreen rendering as it may differ from the one used for scene rendering

  std::array<VkAttachmentDescription, 2> attchmentDescriptions = {};
  // Color attachment
  attchmentDescriptions[0].format = VK_FORMAT_R8G8B8A8_UNORM;
  attchmentDescriptions[0].samples = VK_SAMPLE_COUNT_1_BIT;
  attchmentDescriptions[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  attchmentDescriptions[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  attchmentDescriptions[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  attchmentDescriptions[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  attchmentDescriptions[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  attchmentDescriptions[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  // Depth attachment
  attchmentDescriptions[1].format = fbDepthFormat;
  attchmentDescriptions[1].samples = VK_SAMPLE_COUNT_1_BIT;
  attchmentDescriptions[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  attchmentDescriptions[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  /* The VDP2 window masks are rasterised into this plane at the top of the pass
     and every layer tests it (see VdpWindowTest), so it is cleared like the
     depth; nothing reads it after the field. */
  attchmentDescriptions[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  attchmentDescriptions[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  attchmentDescriptions[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  attchmentDescriptions[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

  VkAttachmentReference colorReference = { 0, VK_IMAGE_LAYOUT_GENERAL/*VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL*/ };
  VkAttachmentReference depthReference = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };

  VkSubpassDescription subpassDescription = {};
  subpassDescription.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  subpassDescription.colorAttachmentCount = 1;
  subpassDescription.pColorAttachments = &colorReference;
  subpassDescription.pDepthStencilAttachment = &depthReference;

  // Use subpass dependencies for layout transitions
  std::array<VkSubpassDependency, 3> dependencies;

  dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
  dependencies[0].dstSubpass = 0;
  dependencies[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dependencies[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
  dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  dependencies[0].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

  dependencies[1].srcSubpass = 0;
  dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
  dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  dependencies[1].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

  dependencies[2].srcSubpass = 0;
  dependencies[2].dstSubpass = 0;
  dependencies[2].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dependencies[2].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dependencies[2].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  dependencies[2].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  dependencies[2].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

  // Create the actual renderpass
  VkRenderPassCreateInfo renderPassInfo = {};
  renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
  renderPassInfo.attachmentCount = static_cast<uint32_t>(attchmentDescriptions.size());
  renderPassInfo.pAttachments = attchmentDescriptions.data();

  //renderPassInfo.subpassCount = 0;
  //renderPassInfo.pSubpasses = VK_NULL_HANDLE; // Optional


  renderPassInfo.subpassCount = 1;
  renderPassInfo.pSubpasses = &subpassDescription;
  renderPassInfo.dependencyCount = static_cast<uint32_t>(dependencies.size());
  renderPassInfo.pDependencies = dependencies.data();

  VK_CHECK_RESULT(vkCreateRenderPass(device, &renderPassInfo, nullptr, &subRenderTarget.renderPass));

  VkImageView attachments[2];
  attachments[0] = subRenderTarget.color.view;
  attachments[1] = subRenderTarget.depth.view;

  VkFramebufferCreateInfo fbufCreateInfo = vks::initializers::framebufferCreateInfo();
  fbufCreateInfo.renderPass = subRenderTarget.renderPass;
  fbufCreateInfo.attachmentCount = 2;
  fbufCreateInfo.pAttachments = attachments;
  fbufCreateInfo.width = subRenderTarget.width;
  fbufCreateInfo.height = subRenderTarget.height;
  fbufCreateInfo.layers = 1;
  VK_CHECK_RESULT(vkCreateFramebuffer(device, &fbufCreateInfo, nullptr, &subRenderTarget.frameBuffer));


  VkSemaphoreCreateInfo semaphore_create_info{};
  semaphore_create_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
  vkCreateSemaphore(device, &semaphore_create_info, nullptr, &subRenderTarget.color._render_complete_semaphore);

  // Fill a descriptor for later use in a descriptor set
  subRenderTarget.descriptor.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  subRenderTarget.descriptor.imageView = subRenderTarget.color.view;
  subRenderTarget.descriptor.sampler = subRenderTarget.sampler;

}

void VIDVulkan::freeSubRenderTarget() {

  VkDevice device = getDevice();
#ifndef __LIBRETRO__
  /* Standalone: wait here.  The libretro callers are the mode change in
     Vdp2DrawStart and deInit, both of which have idled the device already. */
  vkQueueWaitIdle(getVulkanQueue());
#endif

  if (subRenderTarget.sampler != VK_NULL_HANDLE) {
    vkDestroySampler(device, subRenderTarget.sampler, nullptr); subRenderTarget.sampler = VK_NULL_HANDLE;
  }
  if (subRenderTarget.color.image != VK_NULL_HANDLE) {
    vkDestroyImage(device, subRenderTarget.color.image, nullptr); subRenderTarget.color.image = VK_NULL_HANDLE;
  }
  if (subRenderTarget.color.mem != VK_NULL_HANDLE) {
    vkFreeMemory(device, subRenderTarget.color.mem, nullptr); subRenderTarget.color.mem = VK_NULL_HANDLE;
  }
  if (subRenderTarget.color.view != VK_NULL_HANDLE) {
    vkDestroyImageView(device, subRenderTarget.color.view, nullptr); subRenderTarget.color.view = VK_NULL_HANDLE;
  }
  if (subRenderTarget.depth.image != VK_NULL_HANDLE) {
    vkDestroyImage(device, subRenderTarget.depth.image, nullptr); subRenderTarget.depth.image = VK_NULL_HANDLE;
  }
  if (subRenderTarget.depth.mem != VK_NULL_HANDLE) {
    vkFreeMemory(device, subRenderTarget.depth.mem, nullptr); subRenderTarget.depth.mem = VK_NULL_HANDLE;
  }
  if (subRenderTarget.depth.view != VK_NULL_HANDLE) {
    vkDestroyImageView(device, subRenderTarget.depth.view, nullptr); subRenderTarget.depth.view = VK_NULL_HANDLE;
  }
  if (subRenderTarget.frameBuffer != VK_NULL_HANDLE) {
    vkDestroyFramebuffer(device, subRenderTarget.frameBuffer, nullptr); subRenderTarget.frameBuffer = VK_NULL_HANDLE;
  }

  if (subRenderTarget.renderPass != VK_NULL_HANDLE) {
    vkDestroyRenderPass(device, subRenderTarget.renderPass, nullptr); subRenderTarget.renderPass = VK_NULL_HANDLE;
  }


}

void VIDVulkan::blitSubRenderTarget(VkCommandBuffer commandBuffer) {
  VkDevice device = getDevice();
  VkImage dstImage = _renderer->getWindow()->getCurrentImage();

  // Transition destination image to transfer destination layout
  vks::tools::insertImageMemoryBarrier(
    commandBuffer,
    dstImage,
    0,
    VK_ACCESS_TRANSFER_WRITE_BIT,
    VK_IMAGE_LAYOUT_UNDEFINED,
    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    VK_PIPELINE_STAGE_TRANSFER_BIT,
    VK_PIPELINE_STAGE_TRANSFER_BIT,
    VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });


  // Transition swapchain image from present to transfer source layout
  vks::tools::insertImageMemoryBarrier(
    commandBuffer,
    subRenderTarget.color.image,
    VK_ACCESS_MEMORY_READ_BIT,
    VK_ACCESS_TRANSFER_READ_BIT,
    VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
    VK_PIPELINE_STAGE_TRANSFER_BIT,
    VK_PIPELINE_STAGE_TRANSFER_BIT,
    VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

  // Define the region to blit (we will blit the whole swapchain image)
  VkImageBlit imageBlitRegion{};
  imageBlitRegion.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  imageBlitRegion.srcSubresource.layerCount = 1;
  imageBlitRegion.srcOffsets[1].x = subRenderTarget.width;
  imageBlitRegion.srcOffsets[1].y = subRenderTarget.height;
  imageBlitRegion.srcOffsets[1].z = 1;
  imageBlitRegion.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  imageBlitRegion.dstSubresource.layerCount = 1;
  imageBlitRegion.dstOffsets[0].x = originx;
  imageBlitRegion.dstOffsets[0].y = originy;
  imageBlitRegion.dstOffsets[0].z = 0;
  imageBlitRegion.dstOffsets[1].x = originx + finalWidth;
  imageBlitRegion.dstOffsets[1].y = originy + finalHeight;
  imageBlitRegion.dstOffsets[1].z = 1;

  // Issue the blit command
  vkCmdBlitImage(
    commandBuffer,
    subRenderTarget.color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
    dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    1,
    &imageBlitRegion,
    VK_FILTER_NEAREST);


  // Transition destination image to general layout, which is the required layout for mapping the image memory later on
  vks::tools::insertImageMemoryBarrier(
    commandBuffer,
    dstImage,
    VK_ACCESS_TRANSFER_WRITE_BIT,
    VK_ACCESS_MEMORY_READ_BIT,
    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    VK_IMAGE_LAYOUT_GENERAL,
    VK_PIPELINE_STAGE_TRANSFER_BIT,
    VK_PIPELINE_STAGE_TRANSFER_BIT,
    VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

  // Transition back the swap chain image after the blit is done
  vks::tools::insertImageMemoryBarrier(
    commandBuffer,
    subRenderTarget.color.image,
    VK_ACCESS_TRANSFER_READ_BIT,
    VK_ACCESS_MEMORY_READ_BIT,
    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
    VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
    VK_PIPELINE_STAGE_TRANSFER_BIT,
    VK_PIPELINE_STAGE_TRANSFER_BIT,
    VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });


}

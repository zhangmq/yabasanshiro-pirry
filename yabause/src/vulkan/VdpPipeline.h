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

#pragma once

extern "C" {
#include "vidshared.h"
#include "debug.h"
#include "vdp2.h"
#include "yabause.h"
#include "ygl.h"
#include "yui.h"
#include "frameprofile.h"
}

#include "VulkanScene.h"
class VIDVulkan;

#include <vector>
using std::vector;

#include <string>
using std::string;

#include <map>
using std::map;


class TextureManager;
class VertexManager;

#define MAX_UBO_SIZE (256)

/* How a layer tests the field's window mask.

   The GLES renderer sets glStencilFunc per layer, which is dynamic state there.
   Vulkan bakes a pipeline's compare op in at creation, so a layer that tests the
   window mask needs its own pipeline; the reference value and the compare mask
   are dynamic (vkCmdSetStencilReference / vkCmdSetStencilCompareMask) and come
   from the layer's WCTL bits, so one pipeline per compare op covers every layer.

   VDP2 has two logics for several enabled windows: AND (every enabled window
   must contain the pixel) keeps exactly one stencil pattern, which EQUAL
   expresses; OR keeps every pixel of at least one window, i.e. everything but
   one pattern, which needs NOTEQUAL. */
enum VdpWindowTest {
  VDP_WINDOW_TEST_NONE  = 0,  /* no window on this layer: stencil test disabled */
  VDP_WINDOW_TEST_ALL   = 1,  /* AND: keep (stencil & mask) == flag             */
  VDP_WINDOW_TEST_ANY   = 2,  /* OR:  keep (stencil & mask) != flag             */
};

/* The half of a pipeline that depends only on the program id, the polygon mode
   and the render pass -- the compiled VkPipeline and the two layouts.  The
   renderer creates one VdpPipeline object per pipeline *switch* in a field (the
   VDP1 pass alone can switch several hundred times), and every one of those used
   to compile and create its own pipeline: hundreds of identical VkPipelines, and
   ~1 ms of driver work each, in the field where a new scene first appeared.
   The factory owns one of these per id and every object borrows it; the object
   keeps only what really is per-object (its uniform buffer and descriptor set). */
struct VdpPipelineShared {
  VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
  VkPipelineLayout      layout    = VK_NULL_HANDLE;
  VkPipeline            pipeline  = VK_NULL_HANDLE;
  bool                  built     = false;
  /* Pipelines for the other (render pass, window test) combinations this id is
     drawn with.  A pipeline is only usable in a pass it is compatible with, and
     the VDP1 pass runs colour-only (no depth/stencil attachment) on a field
     without a user clip -- never compatible with the attachments the sprite
     pipelines are built against.  The window test is the other axis: a compare
     op is not dynamic state, so a layer that tests the window mask needs a
     pipeline of its own (see VdpWindowTest).  One variant per combination,
     built on first use (see getGraphicsPipeline()). */
  std::map<std::pair<VkRenderPass, int>, VkPipeline> variants;
  /* The factory holds one reference for its map entry, every object that
     borrows the entry holds one more.  The last release destroys the Vulkan
     objects and the entry; that is why a discarded entry can be freed while an
     object that outlives the discard (a VDP2 layer object) keeps it alive. */
  int                   refs      = 0;
  VkDevice              device    = VK_NULL_HANDLE;
};

/* Release one reference; the device must be idle when this reaches zero (both
   callers -- the one-shot discard and teardown -- wait first). */
inline void VdpPipelineSharedRelease(VdpPipelineShared * s) {
  if (s == NULL) return;
  if (--s->refs > 0) return;
  if (s->device != VK_NULL_HANDLE) {
    if (s->pipeline  != VK_NULL_HANDLE) vkDestroyPipeline(s->device, s->pipeline, nullptr);
    for (std::map<std::pair<VkRenderPass, int>, VkPipeline>::iterator it = s->variants.begin();
         it != s->variants.end(); ++it) {
      if (it->second != VK_NULL_HANDLE) vkDestroyPipeline(s->device, it->second, nullptr);
    }
    s->variants.clear();
    if (s->layout    != VK_NULL_HANDLE) vkDestroyPipelineLayout(s->device, s->layout, nullptr);
    if (s->setLayout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(s->device, s->setLayout, nullptr);
  }
  delete s;
}


class ShaderManager {

public:
  static ShaderManager * getInstance() {
    if (instance == nullptr) {
      instance = new ShaderManager();
    }
    return instance;
  }

  static void free() {
    if (instance != nullptr) {
      delete instance;
    }
    instance = nullptr;
  }

  ~ShaderManager();

  void setVulkan(VIDVulkan * vulkan) {
    this->vulkan = vulkan;
  }

  std::string get_shader_header();

  /* Shader modules are cached by the text that is actually handed to shaderc
     (header included) and by the stage, not by the pipeline id: several ids use
     byte-identical GLSL and differ only in pipeline state or in the uniform
     contents, so keying on the id compiled the same source over and over. */
  VkShaderModule getOrCompileShader(const string & code, int type);

private:
  VIDVulkan * vulkan;
  static ShaderManager * instance;
  ShaderManager() {

  }

  map<string, VkShaderModule> shaders;   /* key: "<stage>|<compiled text>" */
  int compile_count = 0;                 /* modules actually compiled */

};


class VdpPipeline {
public:

  VdpPipeline(
    VIDVulkan * vulkan,
    TextureManager * tm,
    VertexManager * vm
  );
  ~VdpPipeline();

  YglPipelineId prgid;
  /* Set by the factory when an id has no dedicated class (the generic object is
     returned instead).  The shader enumeration reports these. */
  bool generic_fallback = false;
  int priority;

  //GLuint prg;
  //GLuint vertexBuffer;
  uint32_t vectexBlock;
  uint32_t vertexOffset;

  /* One field's geometry, written a quad at a time.  `vertices` is storage only:
     its size is the allocated capacity, vertexCount says how much of it the
     field has filled.  The GLES renderer keeps the same thing in prg->quads
     with a currentQuad counter (yglshaderes.c, YglPrintVertex) and the draw
     reads it the same way, so a quad costs one copy and no per-vertex
     bookkeeping.  Quads need no index data: every draw indexes the one shared
     pattern in VertexManager. */
  vector<Vertex> vertices;
  uint32_t vertexCount = 0;

  uint32_t getVertexCount() const { return vertexCount; }
  uint32_t getQuadCount() const { return vertexCount / 4; }
  const Vertex * vertexData() const { return vertices.empty() ? nullptr : &vertices[0]; }
  void clearQuads() { vertexCount = 0; }
  /* Appends count vertices: one quad, or one four-point patch on the
     tessellation path (both are four vertices wide, which is why the quad
     counter covers both). */
  void addVertices(const Vertex * v, uint32_t count);
  void addQuad(const Vertex * v) { addVertices(v, 4); }

  /* True for the patch-list pipelines (the GPU_TESSERATION polygon mode): those
     four vertices are one patch, not a quad, so the draw must not index them. */
  bool isPatchList() const { return !tessControll.empty(); }

  VkBuffer ubo;
  uint32_t uboSize = 0;
  void setUBO(const void * ubo, int size);

  /* One buffer and one memory allocation hold the whole ring; a slot is a byte
     offset into it (see _uniformStride).  Allocated on the first setUBO(). */
  VkBuffer _uniformBuffer = VK_NULL_HANDLE;
  VkDeviceMemory _uniformBufferMemory = VK_NULL_HANDLE;

  /* Several draws can share one pipeline object: the effect blits (mosaic,
     per-line, blur) are single objects used by every layer that needs them, and
     the whole field's draws are recorded before the command buffer is submitted,
     so a single uniform buffer would make all of them read the last write --
     the per-line blit then wrote the second layer's depth over the whole frame.
     One slot per draw, rotating over a small ring (draws in flight are at most
     a few fields' worth), keeps each draw's uniforms its own.  The slots share
     one buffer allocation: each slot is at _uniformStride * slot, where the
     stride covers the device's uniform offset alignment. */
  unsigned _uniformSeq = 0;
  size_t _uniformLast = 0;
  size_t _uniformStride = 0;
  /* Slots in the ring (and descriptor sets, see _descriptorSets): one draw's
     worth of uniform each, chosen in setUBO().  Defined in the .cpp. */
  static const size_t kUniformSlots;


  struct SamplerSet {
    VkImageView img;
    VkSampler smp;
  };

  SamplerSet samplers[32];

  static const int bindIdTexture;
  static const int bindIdColorRam;
  static const int bindIdFbo;
  static const int bindIdLine;

  void setSampler(int id, VkImageView img, VkSampler smp) {
    samplers[id].img = img;
    samplers[id].smp = smp;
  }

  void setRenderPass(VkRenderPass renderPass) {
    this->renderPass = renderPass;
  }

  void moveToVertexBuffer();

  int vaid;
  char uClipMode;
  short ux1, uy1, ux2, uy2;
  int blendmode;
  int preblendmode;
  int bwin0, logwin0, bwin1, logwin1, winmode;
  /* Which window test this object's pipeline carries (VdpWindowTest).  Read
     when the pipeline is built; the draw asks for the variant it needs (see
     getGraphicsPipeline), so the member only has to be right at build time. */
  int windowTest = VDP_WINDOW_TEST_NONE;
  GLuint vertexp;
  GLuint texcoordp;
  GLuint mtxModelView;
  GLuint mtxTexture;
  GLuint color_offset;
  GLuint tex0;
  GLuint tex1;
  float color_offset_val[4];
  int specialPriority = 0;
  int specialcolormode = 0;

  YglVdp1CommonParam * ids;
  float * matrix;
  /*
   * What the field does with this layer after drawing it.  GLES keeps this in
   * the program id (PG_VDP2_MOSAIC / PG_VDP2_BLUR / PG_VDP2_PER_LINE_ALPHA) and
   * aliases that id to the normal program, so the id never selects a different
   * shader; here the layer is drawn with its normal program and this field says
   * which effect pass composites it afterwards.  One effect at most, and the
   * parameters it needs are already here (mosaic[], lineTexture,
   * specialcolormode).
   */
  enum LayerEffect {
    LAYER_EFFECT_NONE = 0,
    LAYER_EFFECT_MOSAIC,
    LAYER_EFFECT_BLUR,
    LAYER_EFFECT_PER_LINE,
  };
  LayerEffect effect = LAYER_EFFECT_NONE;
  int mosaic[2];
  VkImageView lineTexture = VK_NULL_HANDLE;
  int id;
  int colornumber;
  /* TEMPORARY probe (YAB_VK_BLOCK_PROBE=1): which VDP2 layer (0..3 = NBG0..
     NBG3, 4 = RBG0) contributes the quads, so the draw/area table can be read
     per layer the way the GL renderer's program id allows. */
  int probeLayer = -1;

  void createGraphicsPipeline();
  /* Builds the pipeline itself for one render pass.  The pipeline layout and the
     descriptor set layout depend on the bindings only, not on the pass, so a
     variant reuses the ones the first build made. */
  VkPipeline buildPipeline(VkRenderPass pass, int windowTest);
  virtual void updateDescriptorSets();

  /* The factory's shared entry for this object's id (see VdpPipelineShared).
     Set before createGraphicsPipeline(); NULL means "build your own", which is
     what the subclasses outside the factory (the back and window pipelines) do. */
  void setShared(VdpPipelineShared * s) {
    if (shared == s) return;
    if (shared != NULL) VdpPipelineSharedRelease(shared);
    shared = s;
    if (shared != NULL) shared->refs++;
  }


  VkPipelineLayout getPipelineLayout() { return _pipelineLayout; }
  /* The pipeline to bind inside `pass` with the given window test: the one built
     at creation when both are what it was built for (or a pass compatible with
     it, i.e. the renderer's clear variant over the same attachments), otherwise
     a variant built on first use and cached (see VdpPipelineShared::variants).
     Binding a pipeline inside a pass it is not compatible with is undefined
     usage, which is what the sprite pass did on every field without a user clip.
     VK_NULL_HANDLE means "the pass this object was created for". */
  VkPipeline getGraphicsPipeline(VkRenderPass pass = VK_NULL_HANDLE,
                                 int windowTest = VDP_WINDOW_TEST_NONE);
  VkDescriptorSet getDescriptorSete() { return _descriptorSet; }

  VkDescriptorSet _descriptorSet;
  /* One descriptor set per uniform ring slot.  A descriptor set must not be
     rewritten while a command buffer that bound it is still pending, and the
     ring alone does not help there: with a single set every draw pointed it at
     its own slot but the set itself was rewritten each time, so a field in
     flight read the next field's bindings (VUID-vkUpdateDescriptorSets-None-
     03047).  setUBO() picks the slot and the set together; the draw sites keep
     using _descriptorSet, which is the set belonging to the last setUBO(). */
  std::vector<VkDescriptorSet> _descriptorSets;

  std::string get_shader_header();
  VkShaderModule compileShader(const string & code, int type);

  /* Writes this object's vertex/fragment/tessellation texts to the shader dump
     (YAB_VK_SHADERDUMP), with the same header the compile path prepends, so the
     generator builds exactly the modules the renderer would ask for. */
  void dumpShaderTexts();

  VkImageView interuput_texture = VK_NULL_HANDLE;

  bool isNeedBarrier() { return needBarrier; }


protected:

  VIDVulkan * vulkan;
  TextureManager * tm;
  VertexManager * vm;

  VkRenderPass renderPass;

  std::vector<char> readFile(const std::string& filename);

  string vertexShaderName;
  string fragShaderName;
  string tessControll;
  string tessEvaluation;
  string geometry;


  VkDescriptorSetLayout _descriptorSetLayout;
  VkDescriptorPool _descriptorPool;
  VkShaderModule _vertShaderModule;
  VkShaderModule _fragShaderModule;
  VkShaderModule tessControllModule;
  VkShaderModule tessEvaluationModule;
  VkShaderModule geometryModule;
  VkPipelineLayout _pipelineLayout;
  VkPipeline _graphicsPipeline;

  /* This object's own pipeline variants, one per (render pass, window test):
     used when it has no shared entry to cache them in (the back and window
     pipelines, and every object of the standalone renderer). */
  std::map<std::pair<VkRenderPass, int>, VkPipeline> _ownVariants;

  /* Where the three handles above come from: the factory's entry when borrowed,
     NULL when this object built (and then owned) them itself. */
  VdpPipelineShared * shared = NULL;

  virtual void createColorAttachment(VkPipelineColorBlendAttachmentState & colorAttachment);
  virtual void createDpethStencil(VkPipelineDepthStencilStateCreateInfo & depthStencil);
  virtual void createInputAssembly(VkPipelineInputAssemblyStateCreateInfo & inputAssembly);
  virtual void createColorBlending(VkPipelineColorBlendStateCreateInfo & colorBlending, VkPipelineColorBlendAttachmentState & colorAttachment);


  void initDescriptorSets(const vector<int> & bindid);


  vector<int> bindid;

  bool needBarrier = false;

};


class VdpBack : public VdpPipeline {
public:
  VdpBack(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
  virtual void createColorAttachment(VkPipelineColorBlendAttachmentState & colorAttachment);
  /* The GLES renderer draws the back screen with the depth test off
     (yglshaderes.c: YglDrawBackScreen does glDisable(GL_DEPTH_TEST)), and it is
     the first thing a field draws at its lowest depth, so testing and writing
     depth for it is work whose result nothing can observe. */
  void createDpethStencil(VkPipelineDepthStencilStateCreateInfo & depthStencil);
};


class VdpLineBase : public VdpPipeline {
public:
  VdpLineBase(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class VdpLineCol : public VdpLineBase {
public:
  VdpLineCol(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class VdpCramLine : public VdpLineBase {
public:
  VdpCramLine(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};


class VdpPipelineAdd : public VdpPipeline {
public:
  VdpPipelineAdd(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
  void createColorAttachment(VkPipelineColorBlendAttachmentState & color);
};


class VdpPipelineDst : public VdpPipeline {
public:
  VdpPipelineDst(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
  void createColorAttachment(VkPipelineColorBlendAttachmentState & color);
};

class VdpPipelineNoblend : public VdpPipeline {
public:
  VdpPipelineNoblend(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
  void createColorAttachment(VkPipelineColorBlendAttachmentState & color);
};


class VdpPipelineCram : public VdpPipeline {
public:
  VdpPipelineCram(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class VdpPipelineSpecialPriorityColorOffset : public VdpPipeline {
public:
  VdpPipelineSpecialPriorityColorOffset(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};


class VdpPipelineCramSpecialPriority : public VdpPipeline {
public:
  VdpPipelineCramSpecialPriority(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};


class VdpPipelineCramAdd : public VdpPipelineCram {
public:
  VdpPipelineCramAdd(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
  void createColorAttachment(VkPipelineColorBlendAttachmentState & color);
};

class VdpPipelineCramDst : public VdpPipelineCram {
public:
  VdpPipelineCramDst(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
  void createColorAttachment(VkPipelineColorBlendAttachmentState & color);
};

class VdpPipelineCramNoblend : public VdpPipelineCram {
public:
  VdpPipelineCramNoblend(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
  void createColorAttachment(VkPipelineColorBlendAttachmentState & color);
};


/* Writes one window's mask into the field's stencil plane: colour writes off,
   depth untouched, stencil replaced with this window's bit.  Two of them, one
   per VDP2 window (see WindowRenderer). */
class VdpPipelineWindow : public VdpPipeline {
  int id;
public:
  VdpPipelineWindow(int id, VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
  void createColorAttachment(VkPipelineColorBlendAttachmentState & color);
  void createDpethStencil(VkPipelineDepthStencilStateCreateInfo & depthStencil);
  void createInputAssembly(VkPipelineInputAssemblyStateCreateInfo & inputAssembly);
  void createColorBlending(VkPipelineColorBlendStateCreateInfo & colorBlending, VkPipelineColorBlendAttachmentState & colorAttachment);
};


/* GLES's YglBlit* never set a blend state, so an effect blit inherits whatever
   the layer draw left behind.  YglCleanUpWindow (called after the draw when the
   layer has a window) ends with a bare glEnable(GL_BLEND), which is why the
   blend is on even for a layer drawn with blending off, with the factors of the
   last draw that set any.  One blit per inheritable state, chosen per layer. */
enum BlitBlend {
  BLIT_BLEND_SRC = 0,   /* SRC_ALPHA / ONE_MINUS_SRC_ALPHA */
  BLIT_BLEND_NONE,      /* blending off */
  BLIT_BLEND_DST,       /* DST_ALPHA / ONE_MINUS_DST_ALPHA */
  BLIT_BLEND_ADD_SRC,   /* ONE / SRC_ALPHA */
  BLIT_BLEND_ADD_ONE,   /* ONE / ONE */
  BLIT_BLEND_COUNT
};

class VdpPipelineBlit : public VdpPipeline {
public:
  VdpPipelineBlit(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm,
                  BlitBlend blend = BLIT_BLEND_SRC);
  void createColorAttachment(VkPipelineColorBlendAttachmentState & color);
  BlitBlend blend;
};

class VdpPipelineMosaic : public VdpPipelineBlit {
public:
  VdpPipelineMosaic(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm,
      BlitBlend blend = BLIT_BLEND_SRC);
};

class VdpPipelinePerLine : public VdpPipelineBlit {
public:
  VdpPipelinePerLine(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm,
      BlitBlend blend = BLIT_BLEND_SRC);
};

class VdpPipelinePerLineDst : public VdpPipelinePerLine {
public:
  VdpPipelinePerLineDst(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
  void createColorAttachment(VkPipelineColorBlendAttachmentState & color);
};

/* GLES blur_blit_f: a horizontal three-tap blur of the effect target. */
class VdpPipelineBlur : public VdpPipelineBlit {
public:
  VdpPipelineBlur(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm,
      BlitBlend blend = BLIT_BLEND_SRC);
};


//---------------------------------------------------------------------------------------------------
// VDP1 Shaders
class Vdp1GroundShading : public VdpPipeline {
public:
  static int polygonMode;
protected: 
  int clipmode;
public:
  Vdp1GroundShading(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
  virtual void createColorAttachment(VkPipelineColorBlendAttachmentState & color);
  virtual void createDpethStencil(VkPipelineDepthStencilStateCreateInfo & depthStencil);
};

class Vdp1GroundShadingClipInside : public Vdp1GroundShading {
public:
  Vdp1GroundShadingClipInside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class Vdp1GroundShadingClipOutside : public Vdp1GroundShading {
public:
  Vdp1GroundShadingClipOutside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class Vdp1GroundShadingTess : public Vdp1GroundShading {
public:
  Vdp1GroundShadingTess(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};


class Vdp1GroundShadingSpd : public Vdp1GroundShading {
public:
  Vdp1GroundShadingSpd(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class Vdp1GroundShadingSpdClipInside : public Vdp1GroundShadingSpd {
public:
  Vdp1GroundShadingSpdClipInside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class Vdp1GroundShadingSpdClipOutside : public Vdp1GroundShadingSpd {
public:
  Vdp1GroundShadingSpdClipOutside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};


class VDP1GlowShadingAndHalfTransOperation : public Vdp1GroundShading {
public:
  VDP1GlowShadingAndHalfTransOperation(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class VDP1GlowShadingAndHalfTransOperationClipInside : public VDP1GlowShadingAndHalfTransOperation {
public:
  VDP1GlowShadingAndHalfTransOperationClipInside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class VDP1GlowShadingAndHalfTransOperationClipOutside : public VDP1GlowShadingAndHalfTransOperation {
public:
  VDP1GlowShadingAndHalfTransOperationClipOutside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};


class VDP1Mesh : public Vdp1GroundShading {
public:
  VDP1Mesh(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class VDP1MeshClipInside : public VDP1Mesh {
public:
  VDP1MeshClipInside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class VDP1MeshClipOutside : public VDP1Mesh {
public:
  VDP1MeshClipOutside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};


class VDP1HalfLuminance : public Vdp1GroundShading {
public:
  VDP1HalfLuminance(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class VDP1HalfLuminanceClipInside : public VDP1HalfLuminance {
public:
  VDP1HalfLuminanceClipInside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class VDP1HalfLuminanceClipOutside : public VDP1HalfLuminance {
public:
  VDP1HalfLuminanceClipOutside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};


class VDP1Shadow : public VDP1GlowShadingAndHalfTransOperation {
public:
  VDP1Shadow(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class VDP1ShadowClipInside : public VDP1Shadow {
public:
  VDP1ShadowClipInside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};

class VDP1ShadowClipOutsize : public VDP1Shadow {
public:
  VDP1ShadowClipOutsize(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};


class VdpRbgCramLinePipeline : public VdpPipeline {
public:
  VdpRbgCramLinePipeline(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
};


class VDP1SystemClip : public VdpPipeline {
public:
  VDP1SystemClip(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
  virtual void createColorAttachment(VkPipelineColorBlendAttachmentState & color);
  virtual void createDpethStencil(VkPipelineDepthStencilStateCreateInfo & depthStencil);
};


class VDP1UserClip : public VDP1SystemClip {
public:
  VDP1UserClip(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);
  virtual  void createDpethStencil(VkPipelineDepthStencilStateCreateInfo & depthStencil);
};

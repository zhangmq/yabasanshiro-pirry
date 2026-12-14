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
class TextureManager;
class VertexManager;
class CharTexture;
class TextureCache;
class VdpPipelineFactory;
class VdpPipeline;

#include <vector>  
using std::vector;

class Vdp1Renderer {


  // Framebuffer for offscreen rendering
  struct FrameBufferAttachment {
    VkImage image;
    VkDeviceMemory mem;
    VkImageView view;
    VkSemaphore _render_complete_semaphore;
    bool updated;
    bool readed;
  };
  struct OffscreenPass {
    int32_t width, height;
    /* Two variants of the same pass, differing only in the colour load op:
       renderPass loads what the slot holds (used for the field whose CPU-written
       frame buffer was blitted into it), renderPassClear starts every other
       field from transparent black.  Carrying the colour across fields left
       VDP1 trails on screen (a Sonic Jam demo kept its "ZONE 1 / ACT 1" card and
       a trail behind every moving sprite); clearing each field reproduces the
       GL output, which is what the other backends are compared against.  The
       game's own erase command keeps its own pass on the slot that is on
       display (see erase()): folding it into this pass moved it one field later
       and made the bottom line of a boot screen blink at 30 Hz.  The
       attachments, their formats, the subpass layouts and the clear values are
       identical, so one set of pipelines serves both. */
    VkFramebuffer frameBuffer[2];
    VkFramebuffer frameBufferClear[2];
    /* The same colour attachment without a depth/stencil one, for the fields
       that need no user clip: the system clip becomes a scissor rectangle and
       the stencil mask is never read (it cost 38.8% of the VDP1 pass to keep the
       attachments).  Its attachment set differs from the two passes above, so it
       is not compatible with them and the sprite pipelines need a variant per
       program id (VdpPipeline::getGraphicsPipeline). */
    VkRenderPass renderPassNoDepth;
    VkFramebuffer frameBufferNoDepth[2];
    FrameBufferAttachment color[2], depth;
    VkRenderPass renderPass;
    VkRenderPass renderPassClear;
    VkSampler sampler;
    VkDescriptorImageInfo descriptor;
  } offscreenPass;

  struct vdp1Ubo {
    glm::mat4 model;
    glm::vec2 texsize;
    int u_fbowidth;
    int u_fbohegiht;
    float TessLevelInner;
    float TessLevelOuter;
  };

public:

  /* Shader-table enumeration: writes the clear pass's two texts to the dump. */
  void dumpShaderTexts();
  Vdp1Renderer(int width, int height, VIDVulkan * vulkan);
  ~Vdp1Renderer();

  void setUp();

  bool updated = false;

  Vdp2 * fixVdp2Regs = NULL;
  float vdp1wratio = 1.0f;
  float vdp1hratio = 1.0f;

  void drawStart(void);
  void drawEnd(void);
  void NormalSpriteDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer);
  void ScaledSpriteDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer);
  void DistortedSpriteDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer);
  void PolygonDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer);
  void PolylineDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer);
  void LineDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer);
  void UserClipping(u8 * ram, Vdp1 * regs);
  void SystemClipping(u8 * ram, Vdp1 * regs);
  void LocalCoordinate(u8 * ram, Vdp1 * regs);

  void erase();
  void change();

  void setTextureRatio(int vdp2widthratio, int vdp2heightratio);

  VkImageView getFrameBufferImage() {
    blitCpuWrittenFramebuffer(readframe);
    return offscreenPass.color[readframe].view;
  }
  VkSemaphore getFrameBufferSem() {
    if (offscreenPass.color[readframe].updated) {
      offscreenPass.color[readframe].updated = false;
      return offscreenPass.color[readframe]._render_complete_semaphore;
    }
    else {
      return VK_NULL_HANDLE;
    }
  }

  void changeResolution(int width, int height);
  void setVdp2Resolution(int width, int height) {
    vdp2Width = width;
    vdp2Height = height;
  }

  void readFrameBuffer(u32 type, u32 addr, void * out);

  /* The field's vertex/texture uploads are submitted from tm->updateTextureImage()
     at drawEnd; waiting them is part of the field boundary (VIDVulkan::Sync). */
  void waitUploads();

  void writeFrameBuffer(u32 type, u32 addr, u32 val);

  int getMsbShadowCount() {
    return msbShadowCount[readframe];
  }

  /* True when this field's sprites can land inside the [from,to] VDP2 priority
     band, i.e. when compositing the VDP1 frame buffer into that band is not a
     no-op.  The composite program discards every fragment whose sprite priority
     falls outside the band, so drawing a band with no sprites in it costs a
     full-screen pass for nothing; the GLES path returns early from
     YglRenderFrameBuffer on the same test. */
  bool hasSpritePriorityIn(int from, int to) const {
    return !(vdp1_maxpri < from || vdp1_minpri > to);
  }

  void setPolygonMode(POLYGONMODE p) {
    proygonMode = p;
  }

  /* Drop the pipeline set; the ids are rebuilt on demand.  Called when the
     polygon mode changes, because the VDP1 objects pick their shader pair in the
     constructor (and, with the shared pipeline per id, a new object would
     otherwise keep borrowing the pipeline built for the old pair). */
  void discardPipelines();

protected:

  VIDVulkan * vulkan;
  TextureManager * tm;
  VertexManager  * vm;
  VdpPipelineFactory * pipleLineFactory;

  /* Same convention as YglInit(): drawframe is the VDP1 frame being drawn and
     tracks Vdp1External.current_frame (both start at 0 and toggle on every
     Vdp1FrameChange); readframe is the frame VDP2 displays.  Starting the pair
     the other way round made the displayed slot the one the game keeps drawing
     into (and, with a frozen frame-buffer swap, one field of the loading
     sequence showed the buffer being redrawn: a one-frame flash). */
  int readframe = 1;
  int drawframe = 0;

  VdpPipeline *currentPipeLine = nullptr;

  VkBuffer _uniformBuffer;
  VkDeviceMemory _uniformBufferMemory;

  vector<VdpPipeline*> piplelines;

  /* Slot the CPU-written frame buffer was blitted into during this field, or -1.
     drawEnd() skips the per-field clear when it is the slot being drawn. */
  int cpuBlitTarget = -1;

  /* Set when a sprite of this field carries a user clip (CMDPMOD bits 9-10).
     Only then does the field need the stencil attachment: without a user clip
     the system clip is one rectangle and the pass runs with a scissor instead. */
  bool fieldNeedsStencil = false;

  void createCommandPool();
  VkCommandPool _command_pool = VK_NULL_HANDLE;
  std::vector<VkCommandBuffer> _command_buffers;
  uint32_t _current_command_buffer = 0;

  VkCommandBuffer getNextCommandBuffer() {
    VkCommandBuffer rtn = _command_buffers[_current_command_buffer];
#ifdef __LIBRETRO__
    /* Handed out again after ~16 fields (a field takes one or two of the 32),
       while the front end's image ring bounds how far the CPU can run ahead of
       the GPU to about three fields -- so this buffer has finished executing and
       is reset on its own instead of resetting the whole pool, which would
       discard buffers that may still be pending. */
    vkResetCommandBuffer(rtn, 0);
#endif
    _current_command_buffer += 1;
    if (_current_command_buffer >= _command_buffers.size()) {
      _current_command_buffer = 0;
    }
    return rtn;
  }

  uint32_t _current_frame = 0;

  

  VkSubmitInfo submitInfo;

  /* The VDP1 local coordinate lives in Vdp1Regs (localX/localY), the same place
     the GLES renderer keeps it and the state file carries it.  A private copy
     here would be written by LocalCoordinate() and read by the draw calls, but
     Vdp1SaveState() only writes Vdp1Regs, so a state saved by this backend
     would hand the next loader a stale origin and shift every sprite. */

  void createUniformBuffer();
  void prepareOffscreen();

  int width;
  int height;
  int vdp2Width;
  int vdp2Height;

  void readPriority(vdp1cmd_struct *cmd, int * priority, int * colorcl, int * normal_shadow);
  void readTexture(vdp1cmd_struct *cmd, YglSprite *sprite, CharTexture *texture);
  u32 readPolygonColor(vdp1cmd_struct *cmd);

  int genPolygon(YglSprite * input, CharTexture * output, float * colors, TextureCache * c, int cash_flg);

  void makeLinePolygon(s16 *v1, s16 *v2, float *outv);

  void genClearPipeline();

  struct ClearUbo {
    glm::vec4 clearColor;
  } clearUbo;


  std::string get_shader_header() {
#if defined(ANDROID)
    return "#version 310 es\n precision highp float; \n precision highp int;\n";
#else
    return "#version 450\n";
#endif
  }


  VkBuffer _vertexBuffer;
  VkDeviceMemory _vertexBufferMemory;
  VkBuffer _clearUniformBuffer;
  VkDeviceMemory _clearUniformBufferMemory;
  VkDescriptorSet _descriptorSet;
  VkDescriptorSetLayout _descriptorSetLayout;
  VkDescriptorPool _descriptorPool;
  VkShaderModule _vertShaderModule;
  VkShaderModule _fragShaderModule;
  VkPipelineLayout _pipelineLayout;
  VkPipeline _graphicsPipeline;

  Vdp2 baseVdp2Regs;
  void * frameBuffer;

  VkImage dstDeviceImage = VK_NULL_HANDLE;
  VkDeviceMemory dstDeviceImageMemory = VK_NULL_HANDLE;
  VkImage dstImage = VK_NULL_HANDLE;
  VkDeviceMemory dstImageMemory = VK_NULL_HANDLE;
  int dstWidth = -1;
  int dstHeight = -1;

  int cpuFramebufferWriteCount[2];
  uint32_t * cpuWriteBuffer = nullptr;
  int cpuWidth = -1;
  int cpuHeight = -1;

  VkImage writeDeviceImage = VK_NULL_HANDLE;
  VkDeviceMemory writeDeviceImageMemory = VK_NULL_HANDLE;
  VkImage writeImage = VK_NULL_HANDLE;
  VkDeviceMemory writeImageMemory = VK_NULL_HANDLE;
  /* The host writes writeImage through mapped memory and the copy that follows
     uses it as a transfer source; the layout it is actually in has to be
     tracked so the barrier on it does not lie (UNDEFINED while it still has
     never been submitted, TRANSFER_SRC_OPTIMAL afterwards). */
  VkImageLayout writeImageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  int writeWidth = -1;
  int writeHeight = -1;

  void blitCpuWrittenFramebuffer(int target);

  int msbShadowCount[2] = {};

  /* Sprites of the field being drawn: the lowest/highest priority any entry of
     the PRIS block selects.  Set in drawStart from the render snapshot. */
  int vdp1_maxpri = 0;
  int vdp1_minpri = 7;

  /* Set from the video core's polygon mode.  It used to be left uninitialised
     until a mode *change* arrived, so the first renderer of a session ran the
     subdivision decision on stack garbage whenever the configured mode already
     equalled the VIDVulkan default. */
  POLYGONMODE proygonMode = PERSPECTIVE_CORRECTION;

};

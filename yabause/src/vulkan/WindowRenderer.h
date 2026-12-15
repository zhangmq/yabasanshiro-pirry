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
class VdpPipelineWindow;


struct WindowUbo {
  glm::mat4 model;
};

/* One VDP2 window's geometry, rasterised into the field's stencil plane by
   VdpPipelineWindow (see WindowRenderer::drawMask). */
class Vdp2Window {

public:
  Vdp2Window();

  int id;
  vdp2WindowInfo * info;
  int size;
  int isUpdated;
  Vertex * vertex;
  int vertexcnt;

  VIDVulkan * vulkan;
  VdpPipelineWindow * pipeline;
  VkBuffer vertexBuffer;
  VkDeviceMemory vertexBufferMemory;
  VkBuffer stagingBuffer;
  VkDeviceMemory stagingBufferMemory;

  int init(int id, VIDVulkan * vulkan);
  int updateSize(int width, int height);
  /* Copies the geometry generateWindowInfo() wrote into the mapped staging
     buffer over to the device buffer, once per change. */
  int upload(VkCommandBuffer commandBuffer);
  /* Draws the mask.  Called for every field: the field's pass clears its stencil
     plane, so the mask has to be rasterised again even when the window did not
     change. */
  int draw(VkCommandBuffer commandBuffer, VkRenderPass pass);
  int free();

  bool isNeedUpload() {
    return (isUpdated == 1) ? true : false;
  }

};

/* The VDP2 windows (win0, win1), the way the GLES renderer keeps them in its
   main framebuffer's stencil plane: the geometry goes into the field's pass
   before the layers, and each layer tests the plane (see VdpWindowTest).  There
   is no window target and no per-fragment mask sample: that was a separate
   render pass plus one filtered texture fetch per layer fragment. */
class WindowRenderer {

public:
  WindowRenderer(int width, int height, VIDVulkan * vulkan);
  ~WindowRenderer();
  void setUp();
  void changeResolution(int width, int height);

  vdp2WindowInfo * getVdp2WindowInfo(int which) {
    return window[which].info;
  }

  void generateWindowInfo(Vdp2 * fixVdp2Regs, int which);

  void upload(VkCommandBuffer cb);
  void drawMask(VkCommandBuffer commandBuffer, VkRenderPass pass);

protected:
  uint32_t vdp2width;
  uint32_t vdp2height;
  VIDVulkan * vulkan;
  Vdp2Window window[2];
};

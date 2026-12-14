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

#include "WindowRenderer.h"

/* The per-line window generator can emit up to three vertices per scanline
   (a start or a finish per line, plus terminators); at 480 lines that is more
   than the 512 vertices this buffer used to hold, and the old clamp let it go
   to 1023 while the mapping was 512 -- a heap overflow that crashed the
   renderer when a line-table window appeared.  Size the buffers for the worst
   case and stop generating once the margin is gone. */
static const int WINDOW_VERTEX_CAP = 2048;
#include "VIDVulkan.h"
#include "VulkanInitializers.hpp"
#include "VulkanTools.h"
#include "TextureManager.h"
#include "VertexManager.h"
#include "VdpPipelineFactory.h"
#include "VdpPipeline.h"

#define GLM_FORCE_RADIANS
//#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#include <glm/glm.hpp>
#include <glm/vec4.hpp>
#include <glm/mat4x4.hpp>
#include <glm/gtc/matrix_transform.hpp>

#define FB_COLOR_FORMAT VK_FORMAT_R8G8B8A8_UNORM

#include <iostream>

// Macro to check and display Vulkan return results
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

Vdp2Window::Vdp2Window() {
  this->id = -1;
  info = nullptr;
  size = 0;
  isUpdated = 0;
  vertex = nullptr;
  vertexcnt = 0;
  vulkan = nullptr;
  pipeline = nullptr;
  vertexBuffer = VK_NULL_HANDLE;
  vertexBufferMemory = VK_NULL_HANDLE;
  stagingBuffer = VK_NULL_HANDLE;
  stagingBufferMemory = VK_NULL_HANDLE;
}

int Vdp2Window::init(int id, VIDVulkan * vulkan) {

  this->id = id;
  VkDeviceSize bufferSize = sizeof(Vertex) * WINDOW_VERTEX_CAP;
  const VkDevice device = vulkan->getDevice();

  this->vulkan = vulkan;


  pipeline = new VdpPipelineWindow(id, vulkan, vulkan->getTM(), vulkan->getVM());
  pipeline->setRenderPass(vulkan->getRenderPass());
  pipeline->createGraphicsPipeline();


  vulkan->createBuffer(bufferSize,
    VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
    vertexBuffer, vertexBufferMemory);

  vulkan->createBuffer(bufferSize,
    VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
    stagingBuffer, stagingBufferMemory);


  vkMapMemory(device, stagingBufferMemory, 0, bufferSize, 0, (void**)&vertex);
  memset((void*)vertex, 0, bufferSize);


  return 0;
}

int Vdp2Window::upload(VkCommandBuffer commandBuffer) {

  if (vertexcnt <= 0) return 1;

  VkDevice device = vulkan->getDevice();
  vkUnmapMemory(device, stagingBufferMemory);

  VkBufferCopy copyRegion = {};
  copyRegion.srcOffset = 0;
  copyRegion.dstOffset = 0;
  copyRegion.size = vertexcnt * sizeof(Vertex);
  vkCmdCopyBuffer(commandBuffer, stagingBuffer, vertexBuffer, 1, &copyRegion);

  VkDeviceSize bufferSize = sizeof(Vertex) * WINDOW_VERTEX_CAP;
  vkMapMemory(device, stagingBufferMemory, 0, bufferSize, 0, (void**)&vertex);

  /* The device buffer now holds this geometry; it is drawn every field from
     here on, and only a change to the window moves it again. */
  isUpdated = 0;
  return 0;

}

int Vdp2Window::draw(VkCommandBuffer commandBuffer, VkRenderPass pass) {

  if (vertexcnt <= 0) return 1;

  vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
    pipeline->getPipelineLayout(), 0, 1, &pipeline->_descriptorSet, 0, nullptr);

  vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
    pipeline->getGraphicsPipeline(pass));

  /* The reference and the compare mask are dynamic state on every pipeline (the
     layers set them per layer), so the value the pipeline was created with does
     not reach the device: write this window's bit here.  The write mask is not
     dynamic and stays the one the pipeline baked in. */
  vkCmdSetStencilReference(commandBuffer, VK_STENCIL_FACE_FRONT_AND_BACK, 1u << id);
  vkCmdSetStencilCompareMask(commandBuffer, VK_STENCIL_FACE_FRONT_AND_BACK, 0xff);

  VkBuffer vertexBuffers[] = { vertexBuffer };
  VkDeviceSize offsets[] = { 0 };

  vkCmdBindVertexBuffers(commandBuffer,
    0, 1, vertexBuffers, offsets);

  vkCmdDraw(commandBuffer, vertexcnt, 1, 0, 0);

  return 0;
}

int Vdp2Window::updateSize(int width, int height) {
  WindowUbo ubo = {};
  glm::mat4 m4(1.0f);
  ubo.model = glm::ortho(0.0f, (float)width, 0.0f, (float)height, 10.0f, 0.0f);
  pipeline->setUBO(&ubo, sizeof(ubo));
  pipeline->updateDescriptorSets();
  return 0;
}


int Vdp2Window::free() {
  delete pipeline;
  VkDevice device = vulkan->getDevice();
  vkDestroyBuffer(device, vertexBuffer, nullptr);
  vkFreeMemory(device, vertexBufferMemory, nullptr);
  vkDestroyBuffer(device, stagingBuffer, nullptr);
  vkFreeMemory(device, stagingBufferMemory, nullptr);
  return 0;
}

WindowRenderer::WindowRenderer(int width, int height, VIDVulkan * vulkan)
{
  vdp2width = width;
  vdp2height = height;
  this->vulkan = vulkan;

}

void WindowRenderer::setUp() {
  window[0].init(0, vulkan);
  window[0].updateSize(vdp2width, vdp2height);
  window[1].init(1, vulkan);
  window[1].updateSize(vdp2width, vdp2height);
}

WindowRenderer::~WindowRenderer() {
  window[0].free();
  window[1].free();
}

void WindowRenderer::changeResolution(int width, int height) {

  if (width == this->vdp2width && height == this->vdp2height) return;

  this->vdp2width = width;
  this->vdp2height = height;

#ifndef __LIBRETRO__
  /* Same as Vdp1Renderer::changeResolution(): the libretro caller has idled the
     device already; the standalone path has not. */
  vkQueueWaitIdle(vulkan->getVulkanQueue());
#endif
  window[0].updateSize(vdp2width, vdp2height);
  window[1].updateSize(vdp2width, vdp2height);

}

void WindowRenderer::upload(VkCommandBuffer commandbuffer) {
  if (window[0].isNeedUpload() || window[1].isNeedUpload()) {
    window[0].upload(commandbuffer);
    window[1].upload(commandbuffer);
  }
}

void WindowRenderer::drawMask(VkCommandBuffer commandBuffer, VkRenderPass pass) {
  window[0].draw(commandBuffer, pass);
  window[1].draw(commandBuffer, pass);
}

void WindowRenderer::generateWindowInfo(Vdp2 * fixVdp2Regs, int which) {
  bool isWindowUsed = false;
  int i;
  int HShift;
  u32 v = 0;
  u32 LineWinAddr;
  u32 WPSX;
  u32 WPEX;
  u32 WPSY;
  u32 WPEY;
  int lineTableEnable;

  Vdp2Window * w = &window[which];

  if (which == 0) {

    if ((fixVdp2Regs->WCTLA & 0X2) || (fixVdp2Regs->WCTLA & 0X200) || (fixVdp2Regs->WCTLB & 0X2) || (fixVdp2Regs->WCTLB & 0X200) ||
      (fixVdp2Regs->WCTLC & 0X2) || (fixVdp2Regs->WCTLC & 0X200) || (fixVdp2Regs->WCTLD & 0X2) || (fixVdp2Regs->WCTLD & 0X200) || (fixVdp2Regs->RPMD == 0X03)) {
      isWindowUsed = true;
    }
    lineTableEnable = (fixVdp2Regs->LWTA0.part.U & 0x8000);
    LineWinAddr = (u32)((((fixVdp2Regs->LWTA0.part.U & 0x07) << 15) | (fixVdp2Regs->LWTA0.part.L >> 1)) << 2);

    WPSX = fixVdp2Regs->WPSX0;
    WPEX = fixVdp2Regs->WPEX0;
    WPSY = fixVdp2Regs->WPSY0;
    WPEY = fixVdp2Regs->WPEY0;

  }
  else {
    if ((fixVdp2Regs->WCTLA & 0x8) || (fixVdp2Regs->WCTLA & 0x800) || (fixVdp2Regs->WCTLB & 0x8) || (fixVdp2Regs->WCTLB & 0x800) ||
      (fixVdp2Regs->WCTLC & 0x8) || (fixVdp2Regs->WCTLC & 0x800) || (fixVdp2Regs->WCTLD & 0x8) || (fixVdp2Regs->WCTLD & 0x800)) {
      isWindowUsed = true;
    }
    lineTableEnable = (fixVdp2Regs->LWTA1.part.U & 0x8000);
    LineWinAddr = (u32)((((fixVdp2Regs->LWTA1.part.U & 0x07) << 15) | (fixVdp2Regs->LWTA1.part.L >> 1)) << 2);

    WPSX = fixVdp2Regs->WPSX1;
    WPEX = fixVdp2Regs->WPEX1;
    WPSY = fixVdp2Regs->WPSY1;
    WPEY = fixVdp2Regs->WPEY1;

  }

  if (isWindowUsed) {

    // resize to fit resolusion
    if (w->size != vdp2height)
    {
      if (w->info != NULL) free(w->info);
      w->info = (vdp2WindowInfo*)malloc(sizeof(vdp2WindowInfo)*(vdp2height + 8));

      for (i = 0; i < vdp2height; i++)
      {
        w->info[i].WinShowLine = 1;
        w->info[i].WinHStart = 0;
        w->info[i].WinHEnd = 1024;
      }

      w->size = vdp2height;
      w->isUpdated = 1;
    }

    HShift = 0;
    if (vdp2width >= 640) HShift = 0; else HShift = 1;

    if (lineTableEnable) {
      int preHStart = -1;
      int preHEnd = -1;
      int preshowline = 0;
      w->vertexcnt = 0;

      for (v = 0; v < vdp2height; v++)
      {
        if (w->vertexcnt > WINDOW_VERTEX_CAP - 8) break;
        if (v < WPSY || v > WPEY)
        {
          if (w->info[v].WinShowLine) w->isUpdated = 1;
          w->info[v].WinShowLine = 0;
          // finish vertex
          if (w->info[v].WinShowLine != preshowline) {
            w->vertex[w->vertexcnt].pos.y = v;
            w->vertexcnt++;
            w->vertex[w->vertexcnt].pos.x = preHEnd + 1;
            w->vertex[w->vertexcnt].pos.y = v;
            w->vertexcnt++;
            w->vertex[w->vertexcnt].pos.x = preHEnd + 1; // add terminator
            w->vertex[w->vertexcnt].pos.y = v;
            w->vertexcnt++;
          }
        }
        else {
          short HStart = Vdp2RamReadWord(LineWinAddr + (v << 2));
          short HEnd = Vdp2RamReadWord(LineWinAddr + (v << 2) + 2);

          if (HStart < HEnd)
          {
            HStart >>= HShift;
            HEnd >>= HShift;

            if (!(w->info[v].WinHStart == HStart && w->info[v].WinHEnd == HEnd))
            {
              w->isUpdated = 1;
            }

            w->info[v].WinHStart = HStart;
            w->info[v].WinHEnd = HEnd;
            w->info[v].WinShowLine = 1;

          }
          else {
            if (w->info[v].WinShowLine) w->isUpdated = 1;
            w->info[v].WinHStart = 0;
            w->info[v].WinHEnd = 0;
            w->info[v].WinShowLine = 0;

          }

          if (w->info[v].WinShowLine != preshowline) {
            // start vertex
            if (w->info[v].WinShowLine) {
              w->vertex[w->vertexcnt].pos.x = HStart; // add terminator
              w->vertex[w->vertexcnt].pos.y = v;
              w->vertexcnt++;
              w->vertex[w->vertexcnt].pos.x = HStart;
              w->vertex[w->vertexcnt].pos.y = v;
              w->vertexcnt++;
              w->vertex[w->vertexcnt].pos.x = HEnd + 1;
              w->vertex[w->vertexcnt].pos.y = v;
              w->vertexcnt++;
            }
            // finish vertex
            else {
              w->vertex[w->vertexcnt].pos.x = preHStart;
              w->vertex[w->vertexcnt].pos.y = v;
              w->vertexcnt++;
              w->vertex[w->vertexcnt].pos.x = preHEnd + 1;
              w->vertex[w->vertexcnt].pos.y = v;
              w->vertexcnt++;
              w->vertex[w->vertexcnt].pos.x = preHEnd + 1; // add terminator
              w->vertex[w->vertexcnt].pos.y = v;
              w->vertexcnt++;
            }
          }
          else {
            if (w->info[v].WinShowLine) {
              if (HStart != preHStart || HEnd != preHEnd) {
                // close line 
                w->vertex[w->vertexcnt].pos.x = preHStart;
                w->vertex[w->vertexcnt].pos.y = v;
                w->vertexcnt++;
                w->vertex[w->vertexcnt].pos.x = preHEnd + 1;
                w->vertex[w->vertexcnt].pos.y = v;
                w->vertexcnt++;
                w->vertex[w->vertexcnt].pos.x = preHEnd + 1; // add terminator
                w->vertex[w->vertexcnt].pos.y = v;
                w->vertexcnt++;

                // start new line
                w->vertex[w->vertexcnt].pos.x = HStart; // add terminator
                w->vertex[w->vertexcnt].pos.y = v;
                w->vertexcnt++;
                w->vertex[w->vertexcnt].pos.x = HStart;
                w->vertex[w->vertexcnt].pos.y = v;
                w->vertexcnt++;
                w->vertex[w->vertexcnt].pos.x = HEnd + 1;
                w->vertex[w->vertexcnt].pos.y = v;
                w->vertexcnt++;
              }
              // Close polygon, since reach the final line while WinShowLine is true
              else if (v == WPEY - 1) {
                w->vertex[w->vertexcnt].pos.x = HStart;
                w->vertex[w->vertexcnt].pos.y = v;
                w->vertexcnt++;
                w->vertex[w->vertexcnt].pos.x = HEnd + 1;
                w->vertex[w->vertexcnt].pos.y = v;
                w->vertexcnt++;
              }
            }
          }

          if (w->vertexcnt > WINDOW_VERTEX_CAP - 8) {
            w->vertexcnt = WINDOW_VERTEX_CAP - 8;
            break;
          }

          preHStart = HStart;
          preHEnd = HEnd;
        }
        preshowline = w->info[v].WinShowLine;
      }

    }
    else {

      // Check Update
      if (!(w->info[0].WinHStart == (WPSX >> HShift) && w->info[0].WinHEnd == (WPEX >> HShift)))
      {
        w->isUpdated = 1;
      }

      for (v = 0; v < vdp2height; v++)
      {

        w->info[v].WinHStart = WPSX >> HShift;
        w->info[v].WinHEnd = WPEX >> HShift;
        if (v < WPSY || v > WPEY)
        {
          if (w->info[v].WinShowLine) w->isUpdated = 1;
          w->info[v].WinShowLine = 0;
        }
        else {
          if (w->info[v].WinShowLine == 0) w->isUpdated = 1;
          w->info[v].WinShowLine = 1;
        }
      }

      if (WPSX < WPEX) {
        w->vertex[0].pos.x = WPSX >> HShift;
        w->vertex[0].pos.y = WPSY;
        w->vertex[1].pos.x = (WPEX >> HShift) + 1;
        w->vertex[1].pos.y = WPSY;
        w->vertex[2].pos.x = WPSX >> HShift;
        w->vertex[2].pos.y = WPEY + 1;
        w->vertex[3].pos.x = (WPEX >> HShift) + 1;
        w->vertex[3].pos.y = WPEY + 1;
      }
      else {
        w->vertex[0].pos.x = 0;
        w->vertex[0].pos.y = 0;
        w->vertex[1].pos.x = 0;
        w->vertex[1].pos.y = 0;
        w->vertex[2].pos.x = 0;
        w->vertex[2].pos.y = 0;
        w->vertex[3].pos.x = 0;
        w->vertex[3].pos.y = 0;
      }
      w->vertexcnt = 4;
    }

    // no Window is used
  }
  else {
    if (w->size != 0)
    {
      w->isUpdated = 1;
    }

    if (w->info != NULL)
    {
      free(w->info);
      w->info = NULL;
    }
    w->size = 0;
    w->vertexcnt = 0;
  }

}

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

#include "Vdp1Renderer.h"
#include "VIDVulkan.h"
#include "../libretro/log.h"
#include <string.h>
#include "VulkanInitializers.hpp"
#include "VulkanTools.h"
#include "TextureManager.h"
#include "VertexManager.h"
#include "VdpPipelineFactory.h"
#include "VdpPipeline.h"
#include "Renderer.h"
#include "../yab_probe.h"

#include "VkShaderTexts.h"
#include "VkShaderAot.h"
#include "VkGpuProf.h"
#include "VkShaderCompile.h"
#include "../vdp1_tess.h"

#include <chrono>
#include <stdio.h>


#define GLM_FORCE_RADIANS
//#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#include <glm/glm.hpp>
#include <glm/vec4.hpp>
#include <glm/mat4x4.hpp>
#include <glm/gtc/matrix_transform.hpp>


#include <math.h>
#define EPSILON (1e-10 )

#define IS_MESH(a) (a&0x100)
#define IS_GLOWSHADING(a) (a&0x04)
#define IS_REPLACE(a) ((a&0x03)==0x00)
#define IS_DONOT_DRAW_OR_SHADOW(a) ((a&0x03)==0x01)
#define IS_HALF_LUMINANCE(a)   ((a&0x03)==0x02)
#define IS_REPLACE_OR_HALF_TRANSPARENT(a) ((a&0x03)==0x03)

/* TEMPORARY probe: the quad area the sprite pass asks for, per field.  It
   decides whether a backend that reports more fill time is drawing more pixels
   or drawing the same pixels more slowly. */
static double g_vdp1area_q, g_vdp1area_px, g_vdp1area_fields;
static int g_vdp1area_on = -1;

#define FB_COLOR_FORMAT VK_FORMAT_R8G8B8A8_UNORM

/* Optional dump of the VDP1 quads that go through genPolygon(), enabled with
   YAB_VK_TESSDUMP=<path>.  One "F <field>" line at the start of every VDP1
   field, then one "Q ..." line per quad with the data the emission path uses
   (subdivision count, dst, has-colors, size and the four sprite vertices).
   Used to replay real workloads in a standalone benchmark; off by default. */
static FILE *g_qdump = NULL;
static int   g_qdump_ready = 0;
static unsigned long long g_qdump_field = 0;

static FILE *qdump_file(void) {
  if (!g_qdump_ready) {
    const char *p;
    g_qdump_ready = 1;
    p = getenv("YAB_VK_TESSDUMP");
    if (p != NULL && p[0] != '\0') g_qdump = fopen(p, "w");
  }
  return g_qdump;
}


//#define ATLAS_BIAS (0)

extern "C" int YglCalcTextureQ(float   *pnts, float *q);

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


/* Source range of this sprite's texels in VDP1 VRAM, for the texture cache's
   freshness check (same convention as the GLES path, vidogl.c: conservatively the
   16bpp size; in LUT colour mode the content also depends on the 32-byte colour
   table at CMDCOLR<<3). */
extern u32 g_vdp1_decode_gen;

static void SetVdp1Source(TextureManager * tm, const vdp1cmd_struct & cmd) {
  u32 s_w = ((cmd.CMDSIZE >> 8) & 0x3F) * 8;
  u32 s_h = cmd.CMDSIZE & 0xFF;
  u32 s_len = s_w * s_h * 2;
  if (s_len == 0) s_len = 32;
  if (((cmd.CMDPMOD >> 3) & 0x7) == 1)
    tm->setSource((cmd.CMDSRCA << 3) & 0x7FFFF, s_len,
                  ((u32)cmd.CMDCOLR << 3) & 0x7FFFF, 32, YGL_TEXSRC_VDP1);
  else
    tm->setSource((cmd.CMDSRCA << 3) & 0x7FFFF, s_len, 0, 0, YGL_TEXSRC_VDP1);
}

Vdp1Renderer::Vdp1Renderer(int width, int height, VIDVulkan * vulkan) {
  this->vulkan = vulkan;
  this->width = width;
  this->height = height;

  /* The struct is a bag of Vulkan handles and flags: prepareOffscreen() keeps the
     render pass across resolution changes (it depends on the attachment formats,
     not on the extent), so "not created yet" has to be a defined value. */
  memset(&offscreenPass, 0, sizeof(offscreenPass));

  cpuFramebufferWriteCount[0] = 0;
  cpuFramebufferWriteCount[1] = 0;
  cpuWriteBuffer = nullptr;
  cpuWidth = -1;
  cpuHeight = -1;

  /* Take the starting slot from the engine instead of assuming 0.  The engine
     toggles Vdp1External.current_frame and this pair together, so drawframe has
     to equal the engine's current frame at every point in time, including the
     first one; but current_frame outlives this object: Vdp1Init()/Vdp1DeInit()
     leave it alone while the renderer is rebuilt on every content load
     (YabauseInit -> VideoInit).  A hard-coded pair therefore started one slot
     off whenever the previous session ended on slot 1, and because both sides
     toggle together that offset lasted the whole session. */
  drawframe = Vdp1External.current_frame & 1;
  readframe = drawframe ? 0 : 1;


  pipleLineFactory = new VdpPipelineFactory();

}

Vdp1Renderer::~Vdp1Renderer() {

  /* The last field's objects are still in the list (drawStart() moves them to
     the factory's free list at the start of the next field); release them before
     the factory goes away so their shared entries can be destroyed. */
  for (size_t i = 0; i < piplelines.size(); i++) delete piplelines[i];
  piplelines.clear();
  currentPipeLine = nullptr;

  delete pipleLineFactory;
  VkDevice device = vulkan->getDevice();
  vkDestroySampler(device, offscreenPass.sampler, nullptr);
  vkDestroyImage(device, offscreenPass.color[0].image, nullptr);
  vkFreeMemory(device, offscreenPass.color[0].mem, nullptr);
  vkDestroyImageView(device, offscreenPass.color[0].view, nullptr);
  vkDestroyImage(device, offscreenPass.color[1].image, nullptr);
  vkFreeMemory(device, offscreenPass.color[1].mem, nullptr);
  vkDestroyImageView(device, offscreenPass.color[1].view, nullptr);
  vkDestroyImage(device, offscreenPass.depth.image, nullptr);
  vkFreeMemory(device, offscreenPass.depth.mem, nullptr);
  vkDestroyImageView(device, offscreenPass.depth.view, nullptr);
  vkDestroyFramebuffer(device, offscreenPass.frameBuffer[0], nullptr);
  vkDestroyFramebuffer(device, offscreenPass.frameBuffer[1], nullptr);
  vkDestroyFramebuffer(device, offscreenPass.frameBufferClear[0], nullptr);
  vkDestroyFramebuffer(device, offscreenPass.frameBufferClear[1], nullptr);
  vkDestroyFramebuffer(device, offscreenPass.frameBufferNoDepth[0], nullptr);
  vkDestroyFramebuffer(device, offscreenPass.frameBufferNoDepth[1], nullptr);
  vkDestroyRenderPass(device, offscreenPass.renderPass, nullptr);
  offscreenPass.renderPass = VK_NULL_HANDLE;
  vkDestroyRenderPass(device, offscreenPass.renderPassClear, nullptr);
  offscreenPass.renderPassClear = VK_NULL_HANDLE;
  vkDestroyRenderPass(device, offscreenPass.renderPassNoDepth, nullptr);
  offscreenPass.renderPassNoDepth = VK_NULL_HANDLE;

  if (dstImage != VK_NULL_HANDLE) { vkDestroyImage(device, dstImage, nullptr); }
  if (dstImageMemory != VK_NULL_HANDLE) { vkFreeMemory(device, dstImageMemory, nullptr); }
  if (dstDeviceImage != VK_NULL_HANDLE) { vkDestroyImage(device, dstDeviceImage, nullptr); }
  if (dstDeviceImageMemory != VK_NULL_HANDLE) { vkFreeMemory(device, dstDeviceImageMemory, nullptr); }

  if (tm) {
    delete tm;
    tm = nullptr;
  }
  if (vm) {
    delete vm;
    vm = nullptr;
  }
}


void Vdp1Renderer::setUp() {
  createCommandPool();
  createUniformBuffer();
  prepareOffscreen();

  tm = new TextureManager(vulkan);
  tm->init(512, 512);

  vm = new VertexManager(vulkan);
  vm->init(1024 * 128);

  genClearPipeline();

  pipleLineFactory->setRenderPath(offscreenPass.renderPass);

}

void Vdp1Renderer::discardPipelines() {
  /* Drop the factory's free list and shared entries first (it idles the device),
     then release the objects of the last field.  drawStart() would move them to
     the factory's free list, which the discard just emptied, so they would
     survive -- and keep their shared entries alive -- until the next mode
     change. */
  pipleLineFactory->dicardAllPielines();
  for (size_t i = 0; i < piplelines.size(); i++) {
    delete piplelines[i];
  }
  piplelines.clear();
  currentPipeLine = nullptr;
}

void Vdp1Renderer::createUniformBuffer()
{
  VkDeviceSize bufferSize = sizeof(vdp1Ubo);
  vulkan->createBuffer(bufferSize, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, _uniformBuffer, _uniformBufferMemory);
}

void Vdp1Renderer::changeResolution(int width, int height) {

  if (width == this->width && height == this->height) return;

  this->width = width;
  this->height = height;

  VkDevice device = vulkan->getDevice();
#ifndef __LIBRETRO__
  /* Standalone: this can run without a preceding device wait.  The libretro
     caller is Vdp2DrawStart's mode change, which has already idled the device
     through the front end's helper, so waiting again here is redundant. */
  vkQueueWaitIdle(vulkan->getVulkanQueue());
#endif

  vkDestroySampler(device, offscreenPass.sampler, nullptr);
  vkDestroyImage(device, offscreenPass.color[0].image, nullptr);
  vkFreeMemory(device, offscreenPass.color[0].mem, nullptr);
  vkDestroyImageView(device, offscreenPass.color[0].view, nullptr);
  vkDestroyImage(device, offscreenPass.color[1].image, nullptr);
  vkFreeMemory(device, offscreenPass.color[1].mem, nullptr);
  vkDestroyImageView(device, offscreenPass.color[1].view, nullptr);
  vkDestroyImage(device, offscreenPass.depth.image, nullptr);
  vkFreeMemory(device, offscreenPass.depth.mem, nullptr);
  vkDestroyImageView(device, offscreenPass.depth.view, nullptr);
  vkDestroyFramebuffer(device, offscreenPass.frameBuffer[0], nullptr);
  vkDestroyFramebuffer(device, offscreenPass.frameBuffer[1], nullptr);
  vkDestroyFramebuffer(device, offscreenPass.frameBufferClear[0], nullptr);
  vkDestroyFramebuffer(device, offscreenPass.frameBufferClear[1], nullptr);
  vkDestroyFramebuffer(device, offscreenPass.frameBufferNoDepth[0], nullptr);
  vkDestroyFramebuffer(device, offscreenPass.frameBufferNoDepth[1], nullptr);

  prepareOffscreen();
}

void Vdp1Renderer::prepareOffscreen() {

  VkDevice device = vulkan->getDevice();
  VkPhysicalDevice physicalDevice = vulkan->getPhysicalDevice();

  offscreenPass.width = width;
  offscreenPass.height = height;

  // Find a suitable depth format
  VkFormat fbDepthFormat;
  VkBool32 validDepthFormat = vks::tools::getSupportedDepthFormat(physicalDevice, &fbDepthFormat);
  assert(validDepthFormat);

  // Color attachment
  VkImageCreateInfo image = vks::initializers::imageCreateInfo();
  image.imageType = VK_IMAGE_TYPE_2D;
  image.format = FB_COLOR_FORMAT;
  image.extent.width = offscreenPass.width;
  image.extent.height = offscreenPass.height;
  image.extent.depth = 1;
  image.mipLevels = 1;
  image.arrayLayers = 1;
  image.samples = VK_SAMPLE_COUNT_1_BIT;
  image.tiling = VK_IMAGE_TILING_OPTIMAL;
  // We will sample directly from the color attachment
  image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

  VkMemoryAllocateInfo memAlloc = vks::initializers::memoryAllocateInfo();
  VkMemoryRequirements memReqs;

  VK_CHECK_RESULT(vkCreateImage(device, &image, nullptr, &offscreenPass.color[0].image));
  vkGetImageMemoryRequirements(device, offscreenPass.color[0].image, &memReqs);
  memAlloc.allocationSize = memReqs.size;
  //memAlloc.memoryTypeIndex = vulkanDevice->getMemoryType(memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  memAlloc.memoryTypeIndex = vulkan->findMemoryType(memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  //memAlloc.memoryTypeIndex = vulkan->findMemoryType(memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VK_CHECK_RESULT(vkAllocateMemory(device, &memAlloc, nullptr, &offscreenPass.color[0].mem));
  VK_CHECK_RESULT(vkBindImageMemory(device, offscreenPass.color[0].image, offscreenPass.color[0].mem, 0));

  VkImageViewCreateInfo colorImageView = vks::initializers::imageViewCreateInfo();
  colorImageView.viewType = VK_IMAGE_VIEW_TYPE_2D;
  colorImageView.format = FB_COLOR_FORMAT;
  colorImageView.subresourceRange = {};
  colorImageView.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  colorImageView.subresourceRange.baseMipLevel = 0;
  colorImageView.subresourceRange.levelCount = 1;
  colorImageView.subresourceRange.baseArrayLayer = 0;
  colorImageView.subresourceRange.layerCount = 1;
  colorImageView.image = offscreenPass.color[0].image;
  VK_CHECK_RESULT(vkCreateImageView(device, &colorImageView, nullptr, &offscreenPass.color[0].view));


  VK_CHECK_RESULT(vkCreateImage(device, &image, nullptr, &offscreenPass.color[1].image));
  vkGetImageMemoryRequirements(device, offscreenPass.color[1].image, &memReqs);
  memAlloc.allocationSize = memReqs.size;
  //memAlloc.memoryTypeIndex = vulkanDevice->getMemoryType(memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  memAlloc.memoryTypeIndex = vulkan->findMemoryType(memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  //memAlloc.memoryTypeIndex = vulkan->findMemoryType(memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VK_CHECK_RESULT(vkAllocateMemory(device, &memAlloc, nullptr, &offscreenPass.color[1].mem));
  VK_CHECK_RESULT(vkBindImageMemory(device, offscreenPass.color[1].image, offscreenPass.color[1].mem, 0));

  colorImageView = vks::initializers::imageViewCreateInfo();
  colorImageView.viewType = VK_IMAGE_VIEW_TYPE_2D;
  colorImageView.format = FB_COLOR_FORMAT;
  colorImageView.subresourceRange = {};
  colorImageView.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  colorImageView.subresourceRange.baseMipLevel = 0;
  colorImageView.subresourceRange.levelCount = 1;
  colorImageView.subresourceRange.baseArrayLayer = 0;
  colorImageView.subresourceRange.layerCount = 1;
  colorImageView.image = offscreenPass.color[1].image;
  VK_CHECK_RESULT(vkCreateImageView(device, &colorImageView, nullptr, &offscreenPass.color[1].view));


  /* Put both colour attachments into the layout the pass expects to find them
     in (see the attachment descriptions below).  Every later user of the image
     either runs inside the pass or borrows it for a blit and returns it to
     SHADER_READ_ONLY_OPTIMAL before its submission ends, so this is the only
     one-time transition needed. */
  {
    VkCommandBufferAllocateInfo allocInfo = vks::initializers::commandBufferAllocateInfo(
      _command_pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1);
    VkCommandBuffer cmd;
    VK_CHECK_RESULT(vkAllocateCommandBuffers(device, &allocInfo, &cmd));
    VkCommandBufferBeginInfo beginInfo = vks::initializers::commandBufferBeginInfo();
    VK_CHECK_RESULT(vkBeginCommandBuffer(cmd, &beginInfo));
    for (int i = 0; i < 2; i++) {
      vks::tools::insertImageMemoryBarrier(
        cmd,
        offscreenPass.color[i].image,
        0,
        VK_ACCESS_SHADER_READ_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });
    }
    VK_CHECK_RESULT(vkEndCommandBuffer(cmd));
    VkSubmitInfo submitInfo = vks::initializers::submitInfo();
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &cmd;
    VkFenceCreateInfo fenceInfo = vks::initializers::fenceCreateInfo(VK_FLAGS_NONE);
    VkFence fence;
    VK_CHECK_RESULT(vkCreateFence(device, &fenceInfo, nullptr, &fence));
    VK_CHECK_RESULT(yabLibretroVkQueueSubmit(vulkan->getVulkanQueue(), 1, &submitInfo, fence));
    VK_CHECK_RESULT(vkWaitForFences(device, 1, &fence, VK_TRUE, DEFAULT_FENCE_TIMEOUT));
    vkDestroyFence(device, fence, nullptr);
    vkFreeCommandBuffers(device, _command_pool, 1, &cmd);
  }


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
  VK_CHECK_RESULT(vkCreateSampler(device, &samplerInfo, nullptr, &offscreenPass.sampler));

  // Depth stencil attachment
  image.format = fbDepthFormat;
  image.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

  VK_CHECK_RESULT(vkCreateImage(device, &image, nullptr, &offscreenPass.depth.image));
  vkGetImageMemoryRequirements(device, offscreenPass.depth.image, &memReqs);
  memAlloc.allocationSize = memReqs.size;
  memAlloc.memoryTypeIndex = vulkan->findMemoryType(memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  VK_CHECK_RESULT(vkAllocateMemory(device, &memAlloc, nullptr, &offscreenPass.depth.mem));
  VK_CHECK_RESULT(vkBindImageMemory(device, offscreenPass.depth.image, offscreenPass.depth.mem, 0));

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
  depthStencilView.image = offscreenPass.depth.image;
  VK_CHECK_RESULT(vkCreateImageView(device, &depthStencilView, nullptr, &offscreenPass.depth.view));

  /* The pass depends on the attachment formats only, not on the extent, and the
     pipelines the factory builds are created against it.  Rebuilding it on a
     resolution change (what this used to do) left those pipelines pointing at
     the previous pass while the new framebuffers used the new one.  Build it
     once, in setUp(); a resolution change only rebuilds the images below. */
  if (offscreenPass.renderPass == VK_NULL_HANDLE) {
    // Create a separate render pass for the offscreen rendering as it may differ from the one used for scene rendering

    std::array<VkAttachmentDescription, 2> attchmentDescriptions = {};
    // Color attachment
    /* renderPass loads the colour the slot already holds, which is what the
       CPU-written frame buffer path needs: blitCpuWrittenFramebuffer() copies
       this field's image into the slot before the pass starts.  Every other
       field uses renderPassClear below, so the two passes have to agree on the
       layout this pass starts and ends in: the draw() function brings the slot
       in from SHADER_READ_ONLY_OPTIMAL (where the sampling side -- the VDP2
       pass, the CPU blit and the readback -- leaves it) and returns it there
       after the pass.  The attachment itself must be in
       COLOR_ATTACHMENT_OPTIMAL while it is rendered to: a colour attachment
       declared in a sampled layout is undefined usage, and a tiled driver then
       loses its compressed/fast-clear render path. */
    attchmentDescriptions[0].format = FB_COLOR_FORMAT;
    attchmentDescriptions[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attchmentDescriptions[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attchmentDescriptions[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attchmentDescriptions[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attchmentDescriptions[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attchmentDescriptions[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attchmentDescriptions[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    // Depth attachment
    /* The stencil buffer holds VDP1's clip mask: 0 outside the system clip, 1
       inside it and 2 inside the user clip.  The two clip quads only rewrite
       their own rectangles, so anything else has to start at 0 every field --
       the GL renderer clears stencil every frame for the same reason.  LOAD
       from UNDEFINED was both a validation error and driver-dependent (some
       drivers zero the attachment, some keep the previous field's mask).  The
       clear value is {1.0f, 0} in both places that begin this pass. */
    attchmentDescriptions[1].format = fbDepthFormat;
    attchmentDescriptions[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attchmentDescriptions[1].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attchmentDescriptions[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attchmentDescriptions[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    /* The mask never leaves the pass: it is cleared at the start and only
       tested by the sprites that follow within the same field, so storing the
       stencil plane back to memory is pure bandwidth. */
    attchmentDescriptions[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attchmentDescriptions[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attchmentDescriptions[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    /* COLOR_ATTACHMENT_OPTIMAL while the subpass runs.  GENERAL here is the
       legacy of the port's first port: it keeps the driver on its general
       (uncompressed) image path for every fragment written. */
    VkAttachmentReference colorReference = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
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

    VK_CHECK_RESULT(vkCreateRenderPass(device, &renderPassInfo, nullptr, &offscreenPass.renderPass));

    /* Same pass with the colour cleared instead of loaded.  The clear is left to
       the pass, not to a vkCmdClearColorImage recorded before it: a clear outside
       the pass is only ordered by its own barrier, and one that waits at
       TOP_OF_PIPE does not wait for the previous field's fragment shader reads
       of the same image (VDP2 samples one slot while VDP1 redraws the other), so
       the clear and the sampling could overlap -- visible as a torn scene change.
       As a load op the clear runs in COLOR_ATTACHMENT_OUTPUT and is covered by
       the pass's external dependency below. */
    attchmentDescriptions[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    VK_CHECK_RESULT(vkCreateRenderPass(device, &renderPassInfo, nullptr, &offscreenPass.renderPassClear));
    LOG_INFO("vkr: VDP1 offscreen render pass created (%ux%u)", offscreenPass.width, offscreenPass.height);
  }



  VkImageView attachments[2];
  attachments[0] = offscreenPass.color[0].view;
  attachments[1] = offscreenPass.depth.view;

  VkFramebufferCreateInfo fbufCreateInfo = vks::initializers::framebufferCreateInfo();
  fbufCreateInfo.renderPass = offscreenPass.renderPass;
  fbufCreateInfo.attachmentCount = 2;
  fbufCreateInfo.pAttachments = attachments;
  fbufCreateInfo.width = offscreenPass.width;
  fbufCreateInfo.height = offscreenPass.height;
  fbufCreateInfo.layers = 1;
  VK_CHECK_RESULT(vkCreateFramebuffer(device, &fbufCreateInfo, nullptr, &offscreenPass.frameBuffer[0]));


  attachments[0] = offscreenPass.color[1].view;
  attachments[1] = offscreenPass.depth.view;

  fbufCreateInfo.renderPass = offscreenPass.renderPass;
  fbufCreateInfo.attachmentCount = 2;
  fbufCreateInfo.pAttachments = attachments;
  fbufCreateInfo.width = offscreenPass.width;
  fbufCreateInfo.height = offscreenPass.height;
  fbufCreateInfo.layers = 1;
  VK_CHECK_RESULT(vkCreateFramebuffer(device, &fbufCreateInfo, nullptr, &offscreenPass.frameBuffer[1]));

  /* A framebuffer is bound to one render pass, so the clear variant needs its
     own pair over the same two colour images and the same stencil image. */
  attachments[0] = offscreenPass.color[0].view;
  attachments[1] = offscreenPass.depth.view;
  fbufCreateInfo.renderPass = offscreenPass.renderPassClear;
  VK_CHECK_RESULT(vkCreateFramebuffer(device, &fbufCreateInfo, nullptr, &offscreenPass.frameBufferClear[0]));

  attachments[0] = offscreenPass.color[1].view;
  attachments[1] = offscreenPass.depth.view;
  VK_CHECK_RESULT(vkCreateFramebuffer(device, &fbufCreateInfo, nullptr, &offscreenPass.frameBufferClear[1]));

  /* The colour-only pass for fields without a user clip.  It depends on the
     attachment format only, so it is created once (a resolution change rebuilds
     the images and the framebuffers, not the pass); the framebuffers reference
     this resolution's colour views and are rebuilt every time. */
  if (offscreenPass.renderPassNoDepth == VK_NULL_HANDLE) {
    std::array<VkAttachmentDescription, 1> one = {};
    one[0].format = FB_COLOR_FORMAT;
    one[0].samples = VK_SAMPLE_COUNT_1_BIT;
    one[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    one[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    one[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    one[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    one[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    one[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference colorRef = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = {};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &colorRef;
    VkRenderPassCreateInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = 1;
    info.pAttachments = one.data();
    info.subpassCount = 1;
    info.pSubpasses = &sub;
    VkSubpassDependency dep[2] = {};
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dep[0].dstSubpass = 0;
    dep[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep[0].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
    dep[1].srcSubpass = 0;
    dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    dep[1].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
    info.dependencyCount = 2;
    info.pDependencies = dep;
    VK_CHECK_RESULT(vkCreateRenderPass(device, &info, nullptr, &offscreenPass.renderPassNoDepth));
    LOG_INFO("vkr: VDP1 pass without depth/stencil created (scissor clipping)");
  }
  for (int i = 0; i < 2; i++) {
    VkImageView view = offscreenPass.color[i].view;
    VkFramebufferCreateInfo fi = vks::initializers::framebufferCreateInfo();
    fi.renderPass = offscreenPass.renderPassNoDepth;
    fi.attachmentCount = 1;
    fi.pAttachments = &view;
    fi.width = offscreenPass.width;
    fi.height = offscreenPass.height;
    fi.layers = 1;
    VK_CHECK_RESULT(vkCreateFramebuffer(device, &fi, nullptr, &offscreenPass.frameBufferNoDepth[i]));
  }

  VkSemaphoreCreateInfo semaphore_create_info{};
  semaphore_create_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
  vkCreateSemaphore(device, &semaphore_create_info, nullptr, &offscreenPass.color[0]._render_complete_semaphore);
  vkCreateSemaphore(device, &semaphore_create_info, nullptr, &offscreenPass.color[1]._render_complete_semaphore);


  // Fill a descriptor for later use in a descriptor set
  offscreenPass.descriptor.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  offscreenPass.descriptor.imageView = offscreenPass.color[0].view;
  offscreenPass.descriptor.sampler = offscreenPass.sampler;

  //vulkan->transitionImageLayout(offscreenPass.color.image, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

}

void Vdp1Renderer::createCommandPool() {

  VkDevice device = vulkan->getDevice();

  VkCommandPoolCreateInfo pool_create_info{};
  pool_create_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  pool_create_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pool_create_info.queueFamilyIndex = vulkan->getVulkanGraphicsQueueFamilyIndex();
  vkCreateCommandPool(device, &pool_create_info, nullptr, &_command_pool);

  _command_buffers.resize(32);

  VkCommandBufferAllocateInfo	command_buffer_allocate_info{};
  command_buffer_allocate_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  command_buffer_allocate_info.commandPool = _command_pool;
  command_buffer_allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  command_buffer_allocate_info.commandBufferCount = _command_buffers.size();
  vkAllocateCommandBuffers(device, &command_buffer_allocate_info, _command_buffers.data());


}



/* 3D-pipeline probe: how many VDP1 commands reached the renderer, and which
   pipeline ids were asked for, in the last second.  PERFLOG's "vdp1=" counts
   frame-buffer swaps (Vdp1External swap_frame_buffer), not draws: a scene that
   renders into a double-buffered VDP1 frame buffer without swapping, or one
   whose 3D reaches the display through another path, shows vdp1=0 while the
   polygons are still being drawn.  This counter is the direct answer to "is the
   3D pipeline in use" -- it counts the draw calls themselves and which pipeline
   id each field used (vdp1ProbePipelines() builds that part of the line).  One
   line per second while any VDP1 draw happens, plus one line when it goes idle;
   LOG_ENABLED builds only. */
#ifdef __LIBRETRO__
extern unsigned Vdp1FrameBufferReads;
#endif

namespace {

struct Vdp1Probe {
  unsigned sprite;
  unsigned scaled;
  unsigned distorted;
  unsigned polygon;
  unsigned polyline;
  unsigned line;
  unsigned fields;
  unsigned pipelines[PG_MAX];   /* fields in which the id drew something */
};

Vdp1Probe vdp1_probe;

/* "id:fields ..." for the probe line. */
const char * vdp1ProbePipelines() {
  static char text[512];
  size_t n = 0;
  text[0] = '\0';
  for (int i = 0; i < PG_MAX; i++) {
    if (vdp1_probe.pipelines[i] == 0 || n + 16 >= sizeof(text)) continue;
    n += snprintf(text + n, sizeof(text) - n, "%s%d:%u", n ? " " : "", i,
                  vdp1_probe.pipelines[i]);
  }
  return text;
}

bool vdp1_probe_active = false;
std::chrono::steady_clock::time_point vdp1_probe_t0 =
    std::chrono::steady_clock::now();
bool vdp1_probe_started = false;

void vdp1ProbeTick() {
  const std::chrono::steady_clock::time_point now =
      std::chrono::steady_clock::now();
  if (!vdp1_probe_started) {
    vdp1_probe_started = true;
    vdp1_probe_t0 = now;
  }
  const double dt =
      std::chrono::duration_cast<std::chrono::microseconds>(now - vdp1_probe_t0)
          .count() / 1e6;
  if (dt < 1.0) return;
  vdp1_probe_t0 = now;

  const unsigned total = vdp1_probe.sprite + vdp1_probe.scaled +
                         vdp1_probe.distorted + vdp1_probe.polygon +
                         vdp1_probe.polyline + vdp1_probe.line;
  if (total != 0 || vdp1_probe_active) {
#ifdef __LIBRETRO__
    const unsigned fb_reads = Vdp1FrameBufferReads;
    Vdp1FrameBufferReads = 0;
#else
    const unsigned fb_reads = 0;
#endif
    LOG_INFO("3DPROBE cmds=%u sprite=%u scaled=%u distorted=%u polygon=%u "
             "polyline=%u line=%u fields=%u fb_reads=%u pipelines=[%s]",
             total, vdp1_probe.sprite, vdp1_probe.scaled, vdp1_probe.distorted,
             vdp1_probe.polygon, vdp1_probe.polyline, vdp1_probe.line,
             vdp1_probe.fields, fb_reads, vdp1ProbePipelines());
  }
  vdp1_probe_active = (total != 0);
  vdp1_probe = Vdp1Probe();
}

} /* namespace */

void Vdp1Renderer::drawStart(void) {

  fieldNeedsStencil = false;

  int i;
  int maxpri;
  int minpri;
  int line = 0;

  /* Invariant: drawframe tracks Vdp1External.current_frame (see the
     constructor).  Nothing should ever break it; if something does, say so once
     per session instead of letting the whole session render one slot off. */
  if (drawframe != (Vdp1External.current_frame & 1)) {
    static int warned = 0;
    if (warned < 4) {
      LOG_WARN("vkr: VDP1 slot out of step: drawframe=%d current_frame=%d",
               drawframe, (int)(Vdp1External.current_frame & 1));
      warned++;
    }
  }

  for (int i = 0; i < piplelines.size(); i++) {
    pipleLineFactory->garbage(piplelines[i]);
  }
  piplelines.clear();
  currentPipeLine = nullptr;

#ifndef __LIBRETRO__
  /* Standalone: the window's present waits for the queue, so nothing can be
     pending here and the pool is discarded as a whole (original behaviour). */
  vkResetCommandPool(vulkan->getDevice(),this->_command_pool,0);
#else
  /* No pool-wide reset here.  These submissions carry no fence, so "is anything
     still executing?" is not known at this point; resetting the pool would
     discard command buffers that may still be pending -- and the front end also
     references one of its own per slot, so a pool reset is not ours to do
     anyway.  The 32-entry ring in getNextCommandBuffer() is what makes this
     safe instead: a field takes one or two buffers, so a given buffer comes
     round again about 16 fields later, while the front end's image ring keeps
     the CPU at most about three fields ahead of the GPU.  Each buffer is reset
     individually when it is handed out again, by which time it is long done. */
#endif
  tm->reset();
  vm->reset();


  fixVdp2Regs = Vdp2RestoreRegs(0, Vdp2LinesRender);
  if (fixVdp2Regs == NULL) fixVdp2Regs = Vdp2Regs;
  memcpy(&baseVdp2Regs, fixVdp2Regs, sizeof(Vdp2));
  fixVdp2Regs = &baseVdp2Regs;

  {
    /* SPCTL and CCCTL decide what is baked into the atlas texels (priority, colour
       calculation index, shadow flag via VDP1COLOR) and are neither in the cache
       key nor in the VRAM freshness check, so a register change bumps a generation
       that cached sprites have to match (same as vidogl.c). */
    static u32 last_id = 0xFFFFFFFFu;
    u32 id_val = ((u32)fixVdp2Regs->SPCTL << 16) ^ (u32)fixVdp2Regs->CCCTL;
    if (id_val != last_id) { last_id = id_val; g_vdp1_decode_gen++; }
  }

  /* The sprite priority band this field can put on screen, from the same render
     snapshot the command list is decoded from (the GLES renderer computes the
     identical range in VIDOGLVdp1DrawStart).  The VDP2 layer pass composites
     the VDP1 frame buffer into one band at a time; a band outside this range
     would be discarded in full, so the caller skips that draw. */
  {
    u8 *sprprilist = (u8 *)&fixVdp2Regs->PRISA;
    maxpri = 0x00;
    minpri = 0x07;
    for (int i = 0; i < 8; i++) {
      if ((sprprilist[i] & 0x07) < minpri) minpri = (sprprilist[i] & 0x07);
      if ((sprprilist[i] & 0x07) > maxpri) maxpri = (sprprilist[i] & 0x07);
    }
    vdp1_maxpri = maxpri;
    vdp1_minpri = minpri;
  }

  msbShadowCount[drawframe] = 0;

  cpuBlitTarget = -1;

  {
    FILE *f = qdump_file();
    if (f != NULL) fprintf(f, "F %llu\n", ++g_qdump_field);
  }

  /* The clip rectangles below are quads only in this renderer (the GLES backend
     clips with glScissor), and genPolygon() reads w/h/dst/flip; leaving them
     uninitialised made the subdivision decision depend on stack garbage. */
  YglSprite sprite = {};
  piplelines.clear();
  sprite.vertices[0] = (s16)(Vdp1Regs->systemclipX1) * vdp1wratio;
  sprite.vertices[1] = (s16)(Vdp1Regs->systemclipY1) * vdp1hratio;
  sprite.vertices[2] = (s16)(Vdp1Regs->systemclipX2 + 1) * vdp1wratio;
  sprite.vertices[3] = (s16)(Vdp1Regs->systemclipY1) * vdp1hratio;
  sprite.vertices[4] = (s16)(Vdp1Regs->systemclipX2 + 1) * vdp1wratio;
  sprite.vertices[5] = (s16)(Vdp1Regs->systemclipY2 + 1) * vdp1hratio;
  sprite.vertices[6] = (s16)Vdp1Regs->systemclipX1 * vdp1wratio;
  sprite.vertices[7] = (s16)(Vdp1Regs->systemclipY2 + 1) * vdp1hratio;
  sprite.blendmode = VDP1_SYSTEM_CLIP;
  genPolygon(&sprite, NULL, NULL, NULL, 0);


  sprite.vertices[0] = (s16)(Vdp1Regs->userclipX1) * vdp1wratio;
  sprite.vertices[1] = (s16)(Vdp1Regs->userclipY1) * vdp1hratio;
  sprite.vertices[2] = (s16)(Vdp1Regs->userclipX2 + 1) * vdp1wratio;
  sprite.vertices[3] = (s16)(Vdp1Regs->userclipY1) * vdp1hratio;
  sprite.vertices[4] = (s16)(Vdp1Regs->userclipX2 + 1) * vdp1wratio;
  sprite.vertices[5] = (s16)(Vdp1Regs->userclipY2 + 1) * vdp1hratio;
  sprite.vertices[6] = (s16)Vdp1Regs->userclipX1 * vdp1wratio;
  sprite.vertices[7] = (s16)(Vdp1Regs->userclipY2 + 1) * vdp1hratio;
  sprite.blendmode = VDP1_USER_CLIP;
  genPolygon(&sprite, NULL, NULL, NULL, 0);


  /* Decode the list from the render snapshot, not from the live Vdp1Ram the SH2
     is already rewriting for the next field: the snapshot is taken at the
     dispatch under the render join (vdp1.cpp), and the GLES renderer decodes
     from the same pointer (VIDOGLVdp1DrawStart).  Passing live RAM here made the
     two renderers read different command streams. */
  Vdp1DrawCommands(Vdp1RamRender, Vdp1Regs, NULL);

}

void Vdp1Renderer::erase() {

  VkDevice device = vulkan->getDevice();

  u16 color;
  int priority;
  u32 alpha = 0;

  color = Vdp1Regs->EWDR;
  priority = 0;

  if ((color & 0x8000) && (Vdp2Regs->SPCTL & 0x20)) {

    u8 rgb_alpha = 0xF8;
    int tp = 0;
    u8 spmode = Vdp2Regs->SPCTL & 0x0f;
    if (spmode & 0x8) {
      if (!(color & 0xFF)) {
        rgb_alpha = 0;
      }
    }
    // vdp2/hon/p08_12.htm#no8_15
    else if (Vdp2Regs->SPCTL & 0x10) { // Enable Sprite Window
      if (spmode >= 0x2 && spmode <= 0x7) {
        rgb_alpha = 0;
      }
    }
    else {
      //u8 *cclist = (u8 *)&Vdp2Regs->CCRSA;
      //cclist[0] &= 0x1F;
      //u8 rgb_alpha = 0xF8 - (((cclist[0] & 0x1F) << 3) & 0xF8);
      alpha = VDP1COLOR(0, 0, 0, 0, 0);
      alpha >>= 24;
    }
    //alpha = rgb_alpha;
    //priority = Vdp2Regs->PRISA & 0x7;
  }
  else {
    int shadow, normalshadow, colorcalc = 0;
    Vdp1ProcessSpritePixel(Vdp2Regs->SPCTL & 0xF, &color, &shadow, &normalshadow, &priority, &colorcalc);
#if 0
    priority = ((u8 *)&Vdp2Regs->PRISA)[priority] & 0x7;
    if (color == 0) {
      alpha = 0;
      priority = 0;
    }
    else {
      alpha = 0xF8;
    }
#endif
    alpha = VDP1COLOR(1, colorcalc, priority, 0, 0);
    alpha >>= 24;
  }

  clearUbo.clearColor.r = (color & 0x1F) / 31.0f;
  clearUbo.clearColor.g = ((color >> 5) & 0x1F) / 31.0f;
  clearUbo.clearColor.b = ((color >> 10) & 0x1F) / 31.0f;
  clearUbo.clearColor.a = alpha / 255.0f;


  void* data;
  vkMapMemory(device, _clearUniformBufferMemory, 0, sizeof(clearUbo), 0, &data);
  memcpy(data, &clearUbo, sizeof(clearUbo));
  vkUnmapMemory(device, _clearUniformBufferMemory);
  /*
    VkDescriptorBufferInfo bufferInfo = {};
    bufferInfo.buffer = _clearUniformBuffer;
    bufferInfo.offset = 0;
    bufferInfo.range = sizeof(ClearUbo);

    std::array<VkWriteDescriptorSet, 1> descriptorWrites = {};

    descriptorWrites[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    descriptorWrites[0].dstSet = _descriptorSet;
    descriptorWrites[0].dstBinding = 0;
    descriptorWrites[0].dstArrayElement = 0;
    descriptorWrites[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    descriptorWrites[0].descriptorCount = 1;
    descriptorWrites[0].pBufferInfo = &bufferInfo;

    vkUpdateDescriptorSets(device, static_cast<uint32_t>(descriptorWrites.size()), descriptorWrites.data(), 0, nullptr);
  */

  VkClearValue clearValues[2];
  clearValues[0].color = { { 0.0f, 0.0f, 0.0f, 0.0f } };
  clearValues[1].depthStencil = { 1.0f, 0 };

  VkRenderPassBeginInfo renderPassBeginInfo = vks::initializers::renderPassBeginInfo();
  renderPassBeginInfo.renderPass = offscreenPass.renderPass;
  renderPassBeginInfo.framebuffer = offscreenPass.frameBuffer[readframe];
  renderPassBeginInfo.renderArea.extent.width = offscreenPass.width;
  renderPassBeginInfo.renderArea.extent.height = offscreenPass.height;
  renderPassBeginInfo.clearValueCount = 2;
  renderPassBeginInfo.pClearValues = clearValues;

  VkCommandBuffer cb = getNextCommandBuffer();

  VkCommandBufferBeginInfo cmdBufInfo = vks::initializers::commandBufferBeginInfo();
  //vkQueueWaitIdle(vulkan->getVulkanQueue());
  vkBeginCommandBuffer(cb, &cmdBufInfo);
  vkCmdBeginRenderPass(cb, &renderPassBeginInfo, VK_SUBPASS_CONTENTS_INLINE);


  VkViewport viewport = vks::initializers::viewport((float)offscreenPass.width, (float)offscreenPass.height, 0.0f, 1.0f);
  vkCmdSetViewport(cb, 0, 1, &viewport);

  VkRect2D scissor = vks::initializers::rect2D(offscreenPass.width, offscreenPass.height, 0, 0);
  vkCmdSetScissor(cb, 0, 1, &scissor);

  vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
    _pipelineLayout, 0, 1, &_descriptorSet, 0, nullptr);

  vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, _graphicsPipeline);

  VkBuffer vertexBuffers[] = { _vertexBuffer };
  VkDeviceSize offsets[] = { 0 };

  vkCmdBindVertexBuffers(cb,
    0, 1, vertexBuffers, offsets);

  vkCmdDraw(cb, 6, 1, 0, 0);

  vkCmdEndRenderPass(cb);
  vkEndCommandBuffer(cb);

  VkSubmitInfo submit_info{};
  submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submit_info.waitSemaphoreCount = 0;
  submit_info.pWaitSemaphores = nullptr;
  submit_info.pWaitDstStageMask = nullptr;
  submit_info.pWaitDstStageMask = nullptr;
  submit_info.commandBufferCount = 1;
  submit_info.pCommandBuffers = &cb;
  yabLibretroVkQueueSubmit(vulkan->getVulkanQueue(), 1, &submit_info, VK_NULL_HANDLE);
  //vkQueueWaitIdle(vulkan->getVulkanQueue());
  //vkDeviceWaitIdle(device);
}


void Vdp1Renderer::change() {
  u32 current_drawframe = 0;
  current_drawframe = drawframe;
  drawframe = readframe;
  readframe = current_drawframe;
}

#define TESS_COUNT (8)

void Vdp1Renderer::drawEnd(void) {

  vdp1_probe.fields++;
  for (size_t i = 0; i < piplelines.size(); i++) {
    const int id = (int)piplelines[i]->prgid;
    if (id >= 0 && id < PG_MAX) vdp1_probe.pipelines[id]++;
  }
  if (currentPipeLine != nullptr && (int)currentPipeLine->prgid >= 0 &&
      (int)currentPipeLine->prgid < PG_MAX) {
    vdp1_probe.pipelines[(int)currentPipeLine->prgid]++;
  }
  vdp1ProbeTick();

  /* TEMPORARY probe: quad pixels the sprite pass asked for this field. */
  if (g_vdp1area_on > 0) {
    g_vdp1area_fields += 1.0;
    if (((int)g_vdp1area_fields % 240) == 0) {
      LOG_INFO("vdp1area: fields=%.0f quads=%.1f px=%.0f",
               g_vdp1area_fields, g_vdp1area_q / 240.0, g_vdp1area_px / 240.0);
      g_vdp1area_q = 0.0;
      g_vdp1area_px = 0.0;
    }
  }

  VkDevice device = vulkan->getDevice();

  if (currentPipeLine == nullptr) {
    return;
  }

  vdp1Ubo ubo = {};
  glm::mat4 m4(1.0f);
  ubo.model = glm::ortho(0.0f, (float)vulkan->vdp2width, (float)vulkan->vdp2height, 0.0f, 10.0f, 0.0f);
  ubo.texsize.x = tm->texwidth;
  ubo.texsize.y = tm->texheight;
  ubo.u_fbowidth = width;
  ubo.u_fbohegiht = height;
  ubo.TessLevelInner = TESS_COUNT;
  ubo.TessLevelOuter = TESS_COUNT;

  void* data;
  vkMapMemory(device, _uniformBufferMemory, 0, sizeof(vdp1Ubo), 0, &data);
  memcpy(data, &ubo, sizeof(vdp1Ubo));
  vkUnmapMemory(device, _uniformBufferMemory);

  if (currentPipeLine != nullptr) {
    piplelines.push_back(currentPipeLine);
  }
  for (int i = 0; i < piplelines.size(); i++) {
    piplelines[i]->moveToVertexBuffer();
    piplelines[i]->setUBO(&ubo, sizeof(vdp1Ubo));
    piplelines[i]->setSampler(VdpPipeline::bindIdTexture, tm->geTextureImageView(), tm->getTextureSampler());
    piplelines[i]->setSampler(VdpPipeline::bindIdFbo, offscreenPass.color[drawframe].view, offscreenPass.sampler);
  }

  tm->updateTextureImage([&](VkCommandBuffer commandBuffer) {
    vm->flush(commandBuffer);
  });

  /* The CPU-written frame buffer is uploaded with its own submission, so it has
     to run before this record starts using the colour attachment as a render
     target: the old call sat inside the render pass and had that submission
     move the attachment to TRANSFER_DST_OPTIMAL while the pass was drawing into
     it (the pass assumes GENERAL).  The blit only writes colour, which the
     system/user clip pipelines never touch, so doing it before them is the same
     order the old loop produced.  It also has to run before the pass variant is
     chosen below, because it is what decides whether this field starts from the
     slot's content or from a cleared one. */
  blitCpuWrittenFramebuffer(drawframe);

  VkClearValue clearValues[2];
  clearValues[0].color = { { 0.0f, 0.0f, 0.0f, 0.0f } };
  clearValues[1].depthStencil = { 1.0f, 0 };

  VkRenderPassBeginInfo renderPassBeginInfo = vks::initializers::renderPassBeginInfo();
  /* VDP1's frame buffer does not carry over from one field to the next here.
     renderPassClear does that as its colour load op; see the pass comment in
     prepareOffscreen().  The one exception is the game's own CPU-written frame
     buffer, which blitCpuWrittenFramebuffer() just copied into this slot -- that
     is this field's content already, so the slot is loaded instead. */
  /* TEMPORARY probes: YAB_VK_VDP1_LOAD=1 loads the colour instead of clearing it
     (separates the per-field clear from the sprite draws) and
     YAB_VK_VDP1_NODRAW=1 keeps the pass but drops the draws (leaves the clear
     and the store). */
  static int vdp1_load = -1, vdp1_nodraw = -1;
  if (vdp1_load < 0) {
    const char *e = getenv("YAB_VK_VDP1_LOAD");
    vdp1_load = (e != NULL && e[0] == '1');
    e = getenv("YAB_VK_VDP1_NODRAW");
    vdp1_nodraw = (e != NULL && e[0] == '1');
  }
  const bool keepColor = (cpuBlitTarget == drawframe) || vdp1_load;
  /* A user clip is the only thing the stencil is needed for; without one the
     sprite pass runs colour-only and the system clip is a scissor rectangle. */
  const bool useStencil = fieldNeedsStencil || keepColor;
  if (useStencil) {
    renderPassBeginInfo.renderPass =
      keepColor ? offscreenPass.renderPass : offscreenPass.renderPassClear;
    renderPassBeginInfo.framebuffer =
      keepColor ? offscreenPass.frameBuffer[drawframe] : offscreenPass.frameBufferClear[drawframe];
  } else {
    renderPassBeginInfo.renderPass = offscreenPass.renderPassNoDepth;
    renderPassBeginInfo.framebuffer = offscreenPass.frameBufferNoDepth[drawframe];
    renderPassBeginInfo.clearValueCount = 1;
  }

  /* The pass the sprites are drawn in, as the pipeline's key: the colour-only
     pass has no depth/stencil attachment, so the pipelines built for the
     depth/stencil one are not compatible with it and each id needs its own
     variant there.  renderPassClear differs from renderPass only in its load
     op, which compatibility ignores, so it uses the same pipelines. */
  const VkRenderPass sprite_pass = useStencil ? offscreenPass.renderPass
                                              : offscreenPass.renderPassNoDepth;
  renderPassBeginInfo.renderArea.extent.width = offscreenPass.width;
  renderPassBeginInfo.renderArea.extent.height = offscreenPass.height;
  renderPassBeginInfo.clearValueCount = 2;
  renderPassBeginInfo.pClearValues = clearValues;

  VkCommandBuffer cb = getNextCommandBuffer();

  {
    const char *e = getenv("YAB_VK_SLOTS");
    if (e != NULL && e[0] == '1') {
      static unsigned long long n = 0;
      LOGI("vkr: draw n=%llu draw=%d read=%d pipes=%d blit=%d",
           ++n, drawframe, readframe, (int)piplelines.size(), cpuBlitTarget);
    }
  }

  VkCommandBufferBeginInfo cmdBufInfo = vks::initializers::commandBufferBeginInfo();
  vkBeginCommandBuffer(cb, &cmdBufInfo);
  VkGpuProf::vdp1Begin(cb);

  //tm->updateTextureImage();

  /* The slot rests in SHADER_READ_ONLY_OPTIMAL (that is where the VDP2 pass
     samples it, where the CPU blit leaves it and what the readback expects);
     the pass renders in COLOR_ATTACHMENT_OPTIMAL.  Both transitions are in this
     command buffer, so the ordering is the submission's. */
  vks::tools::insertImageMemoryBarrier(
    cb,
    offscreenPass.color[drawframe].image,
    VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
    VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

  vkCmdBeginRenderPass(cb, &renderPassBeginInfo, VK_SUBPASS_CONTENTS_INLINE);

  /* Without a stencil, the system clip (0,0)-(systemclipX2, systemclipY2) is the
     scissor; sprite coordinates reach the framebuffer through the ortho
     projection over vdp2width/vdp2height, so they scale by width/vdp2width. */
  /* Always: a field that does have a user clip still runs its no-clip sprites
     with the stencil test off, and the system clip is the scissor for them. */
  {
    const float ow = (vulkan->vdp2width > 0) ? (float)vulkan->vdp2width : (float)offscreenPass.width;
    const float oh = (vulkan->vdp2height > 0) ? (float)vulkan->vdp2height : (float)offscreenPass.height;
    const float sx = (float)offscreenPass.width / ow;
    const float sy = (float)offscreenPass.height / oh;
    int x0 = (int)((float)Vdp1Regs->systemclipX1 * vdp1wratio * sx);
    int y0 = (int)((float)Vdp1Regs->systemclipY1 * vdp1hratio * sy);
    int x1 = (int)((float)(Vdp1Regs->systemclipX2 + 1) * vdp1wratio * sx);
    int y1 = (int)((float)(Vdp1Regs->systemclipY2 + 1) * vdp1hratio * sy);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)offscreenPass.width) x1 = (int)offscreenPass.width;
    if (y1 > (int)offscreenPass.height) y1 = (int)offscreenPass.height;
    if (x1 <= x0 || y1 <= y0) { x0 = 0; y0 = 0; x1 = (int)offscreenPass.width; y1 = (int)offscreenPass.height; }
    VkRect2D sysclip;
    sysclip.offset.x = x0; sysclip.offset.y = y0;
    sysclip.extent.width = (uint32_t)(x1 - x0); sysclip.extent.height = (uint32_t)(y1 - y0);
    vkCmdSetScissor(cb, 0, 1, &sysclip);
  }

  VkViewport viewport = vks::initializers::viewport((float)offscreenPass.width, (float)offscreenPass.height, 0.0f, 1.0f);
  vkCmdSetViewport(cb, 0, 1, &viewport);

  VkRect2D scissor = vks::initializers::rect2D(offscreenPass.width, offscreenPass.height, 0, 0);
  vkCmdSetScissor(cb, 0, 1, &scissor);


  VkDeviceSize offsets[1] = { 0 };

  // Mirrored scene
  //vkCmdBindDescriptorSets(drawCmdBuffers[i], VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayouts.shaded, 0, 1, &descriptorSets.offscreen, 0, NULL);
  //vkCmdBindPipeline(drawCmdBuffers[i], VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines.shadedOffscreen);

  if (vdp1_nodraw) piplelines.clear();
  /* TEMPORARY probe: draws and vertices the sprite pass issues per field, to
     compare the geometry volume with the GL path's.  One line every 240 fields.
     Counts what the loop below really binds and draws: a pipeline is bound and
     one vkCmdDraw is issued per non-empty pipeline. */
  {
    static int vdp1_probe = -1;
    static double acc_draws, acc_verts, acc_pipes, acc_n;
    if (vdp1_probe < 0) {
      const char *e = getenv("YAB_VDP1PROBE");
      vdp1_probe = (e != NULL) ? (e[0] == '1') : (YAB_PROBE_DEFAULT_ON != 0);
    }
    if (vdp1_probe) {
      double d = 0, v = 0;
      for (uint32_t i = 0; i < piplelines.size(); i++)
        if (piplelines[i]->getVertexCount() > 0) { d += 1.0; v += (double)piplelines[i]->getVertexCount(); }
      acc_draws += d; acc_verts += v; acc_pipes += (double)piplelines.size(); acc_n += 1.0;
      if (((int)acc_n % 240) == 0) {
        LOG_INFO("vdp1probe: fields=%.0f draws=%.2f pipes=%.2f verts=%.0f",
                 acc_n, acc_draws / acc_n, acc_pipes / acc_n, acc_verts / acc_n);
        acc_draws = acc_verts = acc_pipes = acc_n = 0.0;
      }
    }
  }
  for (uint32_t i = 0; i < piplelines.size(); i++) {

    if (!useStencil && (piplelines[i]->prgid == PG_VDP1_SYSTEM_CLIP ||
                        piplelines[i]->prgid == PG_VDP1_USER_CLIP)) {
      /* The clip quads only write the stencil mask; with a colour-only pass the
         system clip is the scissor and a user clip cannot be active here. */
      continue;
    }

    if (piplelines[i]->getVertexCount() > 0) {

      piplelines[i]->updateDescriptorSets();

      if (piplelines[i]->isNeedBarrier()) {

        /*
        vkCmdEndRenderPass(_command_buffers[fi]);
        vkCmdBeginRenderPass(_command_buffers[fi], &renderPassBeginInfo, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport viewport = vks::initializers::viewport((float)offscreenPass.width, (float)offscreenPass.height, 0.0f, 1.0f);
        vkCmdSetViewport(_command_buffers[fi], 0, 1, &viewport);
        VkRect2D scissor = vks::initializers::rect2D(offscreenPass.width, offscreenPass.height, 0, 0);
        vkCmdSetScissor(_command_buffers[fi], 0, 1, &scissor);
        */

        VkImageMemoryBarrier imageMemoryBarrier = vks::initializers::imageMemoryBarrier();
        imageMemoryBarrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        imageMemoryBarrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        imageMemoryBarrier.image = offscreenPass.color[drawframe].image;
        imageMemoryBarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        imageMemoryBarrier.subresourceRange.baseMipLevel = 0;
        imageMemoryBarrier.subresourceRange.levelCount = 1;
        imageMemoryBarrier.subresourceRange.baseArrayLayer = 0;
        imageMemoryBarrier.subresourceRange.layerCount = 1;

        vkCmdPipelineBarrier(
          cb,
          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
          VK_DEPENDENCY_BY_REGION_BIT, 0, nullptr, 0, nullptr, 1, &imageMemoryBarrier);

      }

      vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
        piplelines[i]->getPipelineLayout(), 0, 1, &piplelines[i]->_descriptorSet, 0, nullptr);
      vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, piplelines[i]->getGraphicsPipeline(sprite_pass));

      VkBuffer vertexBuffers[] = { vm->getVertexBuffer(piplelines[i]->vectexBlock) };
      VkDeviceSize offsets[] = { piplelines[i]->vertexOffset };

      vkCmdBindVertexBuffers(cb, 0, 1, vertexBuffers, offsets);

#ifdef YAB_VDP1_TINYSCISSOR
      /* TEMPORARY probe (build with -DYAB_VDP1_TINYSCISSOR=1): keep every bind,
         pipeline switch and draw, but clip the fill to one pixel.  The difference
         against the normal build is the sprite pass's fill cost; what is left is
         the per-draw state-change cost.  The picture is garbage, timing is not. */
      {
        VkRect2D tiny = vks::initializers::rect2D(1, 1, 0, 0);
        vkCmdSetScissor(cb, 0, 1, &tiny);
      }
#endif

      if (piplelines[i]->isPatchList()) {
        /* Four control points per patch, never indexed. */
        vkCmdDraw(cb, piplelines[i]->getVertexCount(), 1, 0, 0);
      }
      else {
        /* Four corners per quad and the one shared index pattern (see
           VertexManager::getQuadIndexBuffer): the GLES path expands every quad
           into six vertices and draws them with glDrawArrays. */
        uint32_t quads = piplelines[i]->getQuadCount();
        vkCmdBindIndexBuffer(cb, vm->getQuadIndexBuffer(quads), 0, VK_INDEX_TYPE_UINT16);
        vkCmdDrawIndexed(cb, quads * 6, 1, 0, 0, 0);
      }

      if (piplelines[i]->prgid != PG_VDP1_SYSTEM_CLIP && piplelines[i]->prgid != PG_VDP1_USER_CLIP) {
        this->cpuFramebufferWriteCount[0] = 0;
        this->cpuFramebufferWriteCount[1] = 0;
      }
    }
  }

  {
    FILE *f = qdump_file();
    if (f != NULL) fflush(f);
  }

  {
    /* Optional probe for B1.  Every draw indexes the shared quad pattern with
       uint16, so a pass that grows past 65536 vertices cannot be addressed;
       count instead of clamping to find out whether any title gets close.  Also
       reports the MSB shadow count of both slots: it is accumulated for the
       field being drawn and sampled for the field being read, so a difference
       means the shadow pass trails one field. */
    const char *e = getenv("YAB_VK_B1");
    if (e != NULL && e[0] == '1') {
      static unsigned long long n = 0;
      unsigned maxv = 0;
      int over = 0;
      if (vdp1_nodraw) piplelines.clear();
  /* TEMPORARY probe (YAB_VDP1PROBE=1): draws and vertices the sprite pass issues
     per field, to compare the geometry volume with the GL path's. */
  {
    static int vdp1_probe = -1;
    static double acc_draws, acc_verts, acc_n;
    if (vdp1_probe < 0) { const char *e = getenv("YAB_VDP1PROBE"); vdp1_probe = (e != NULL && e[0] == '1'); }
    if (vdp1_probe) {
      double d = 0, v = 0;
      for (uint32_t i = 0; i < piplelines.size(); i++)
        if (piplelines[i]->getVertexCount() > 0) { d += 1.0; v += (double)piplelines[i]->getVertexCount(); }
      acc_draws += d; acc_verts += v; acc_n += 1.0;
      if (((int)acc_n % 60) == 0) {
        fprintf(stderr, "vdp1probe: fields=%.0f draws=%.1f verts=%.0f\n", acc_n, acc_draws / acc_n, acc_verts / acc_n);
        acc_draws = acc_verts = acc_n = 0.0;
      }
    }
  }
  for (uint32_t i = 0; i < piplelines.size(); i++) {
        const unsigned v = (unsigned)piplelines[i]->getVertexCount();
        if (v > maxv) maxv = v;
        if (v > 65536u) over++;
      }
      LOGI("vkb1: field=%llu pipes=%d maxverts=%u over=%d shadows=%d/%d sdctl=%04X",
           ++n, (int)piplelines.size(), maxv, over,
           msbShadowCount[drawframe], msbShadowCount[readframe],
           (unsigned)baseVdp2Regs.SDCTL);
    }
  }

  vkCmdEndRenderPass(cb);

  vks::tools::insertImageMemoryBarrier(
    cb,
    offscreenPass.color[drawframe].image,
    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
    VK_ACCESS_MEMORY_READ_BIT,
    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
    VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

  VkGpuProf::vdp1End(cb);

  vkEndCommandBuffer(cb);


  vector<VkSemaphore> waitSem;

  VkSemaphore texSem = tm->getCompleteSemaphore();
  if (texSem != VK_NULL_HANDLE) {
    waitSem.push_back(texSem);
  }

  VkPipelineStageFlags graphicsWaitStageMasks[] = { VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT };

  // Submit command buffer
  VkSubmitInfo submit_info{};
  submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submit_info.waitSemaphoreCount = waitSem.size();
  submit_info.pWaitSemaphores = waitSem.data();
  submit_info.pWaitDstStageMask = graphicsWaitStageMasks;
  submit_info.commandBufferCount = 1;
  submit_info.pCommandBuffers = &cb;
  submit_info.signalSemaphoreCount = 0; //1;
  submit_info.pSignalSemaphores = nullptr; // &offscreenPass.color[fi]._render_complete_semaphore;
  yabLibretroVkQueueSubmit(vulkan->getVulkanQueue(), 1, &submit_info, VK_NULL_HANDLE);
  offscreenPass.color[drawframe].updated = true;
  offscreenPass.color[drawframe].readed = false;

  //vkQueueWaitIdle(vulkan->getVulkanQueue());
  //vkDeviceWaitIdle(device);

  //transitionImageLayout(offscreenPass.color.image, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);


  updated = true;
}


void Vdp1Renderer::setTextureRatio(int vdp2widthratio, int vdp2heightratio)
{
  float vdp1w = 1;
  float vdp1h = 1;

  // may need some tweaking

  // Figure out which vdp1 screen mode to use
  switch (Vdp1Regs->TVMR & 7)
  {
  case 0:
  case 2:
  case 3:
    vdp1w = 1;
    break;
  case 1:
    vdp1w = 2;
    break;
  default:
    vdp1w = 1;
    vdp1h = 1;
    break;
  }

  // Is double-interlace enabled?
  if (Vdp1Regs->FBCR & 0x8) {
    vdp1h = 2;
    //vdp1_interlace = (Vdp1Regs->FBCR & 0x4) ? 2 : 1;
  }
  else {
    //vdp1_interlace = 0;
  }

  vdp1wratio = (float)vdp2widthratio / vdp1w;
  vdp1hratio = (float)vdp2heightratio / vdp1h;
}


void Vdp1Renderer::NormalSpriteDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer) {
  vdp1_probe.sprite++;
  vdp1cmd_struct cmd;
  YglSprite sprite;
  CharTexture texture;
  TextureCache cash;
  u64 tmp;
  s16 x, y;
  u16 CMDPMOD;
  u16 color2;
  float col[4 * 4];
  int i;
  short CMDXA;
  short CMDYA;


  Vdp1ReadCommand(&cmd, Vdp1Regs->addr, Vdp1RamRender);
  if ((cmd.CMDSIZE & 0x8000)) {
    regs->EDSR |= 2;
    return; // BAD Command
  }

  sprite.dst = 0;
  sprite.blendmode = VDP1_COLOR_CL_REPLACE;
  sprite.linescreen = 0;

  CMDXA = cmd.CMDXA;
  CMDYA = cmd.CMDYA;

  if ((CMDXA & 0x1000)) CMDXA |= 0xE000; else CMDXA &= ~(0xE000);
  if ((CMDYA & 0x1000)) CMDYA |= 0xE000; else CMDYA &= ~(0xE000);

  x = CMDXA + Vdp1Regs->localX;
  y = CMDYA + Vdp1Regs->localY;
  sprite.w = ((cmd.CMDSIZE >> 8) & 0x3F) * 8;
  sprite.h = cmd.CMDSIZE & 0xFF;
  if (sprite.w == 0 || sprite.h == 0) {
    return; //bad command
  }

  sprite.flip = (cmd.CMDCTRL & 0x30) >> 4;

  sprite.vertices[0] = (int)((float)x * vdp1wratio);
  sprite.vertices[1] = (int)((float)y * vdp1hratio);
  sprite.vertices[2] = (int)((float)(x + sprite.w) * vdp1wratio);
  sprite.vertices[3] = (int)((float)y * vdp1hratio);
  sprite.vertices[4] = (int)((float)(x + sprite.w) * vdp1wratio);
  sprite.vertices[5] = (int)((float)(y + sprite.h) * vdp1hratio);
  sprite.vertices[6] = (int)((float)x * vdp1wratio);
  sprite.vertices[7] = (int)((float)(y + sprite.h) * vdp1hratio);

  tmp = cmd.CMDSRCA;
  tmp <<= 16;
  tmp |= cmd.CMDCOLR;
  tmp <<= 16;
  tmp |= cmd.CMDSIZE;
  tmp <<= 16;
  tmp |= cmd.CMDPMOD;

  sprite.priority = 8;

  CMDPMOD = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x4);
  // damaged data
  if (((cmd.CMDPMOD >> 3) & 0x7) > 5) {
    return;
  }

  sprite.uclipmode = (CMDPMOD >> 9) & 0x03;

  //if ((CMDPMOD & 0x8000) != 0)
  //{
  //  tmp |= 0x00020000;
  //}

  if (IS_REPLACE(CMDPMOD)) {
    sprite.blendmode = VDP1_COLOR_CL_REPLACE;
  }
  else if (IS_DONOT_DRAW_OR_SHADOW(CMDPMOD)) {
    sprite.blendmode = VDP1_COLOR_CL_SHADOW;
  }
  else if (IS_HALF_LUMINANCE(CMDPMOD)) {
    sprite.blendmode = VDP1_COLOR_CL_HALF_LUMINANCE;
  }
  else if (IS_REPLACE_OR_HALF_TRANSPARENT(CMDPMOD)) {
    //tmp |= 0x00010000;
    sprite.blendmode = VDP1_COLOR_CL_GROW_HALF_TRANSPARENT;
  }
  if (IS_MESH(CMDPMOD)) {
    //tmp |= 0x00010000;
    sprite.blendmode = VDP1_COLOR_CL_MESH;
  }

  if ((CMDPMOD & 4))
  {
    for (i = 0; i < 4; i++)
    {
      color2 = T1ReadWord(Vdp1RamRender, (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x1C) << 3) + (i << 1));
      col[(i << 2) + 0] = (float)((color2 & 0x001F)) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 1] = (float)((color2 & 0x03E0) >> 5) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 2] = (float)((color2 & 0x7C00) >> 10) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 3] = 1.0f;
    }

    if (sprite.w > 0 && sprite.h > 0)
    {
      SetVdp1Source(tm, cmd);
      if (tm->isCached(tmp, &cash)) {
        genPolygon(&sprite, NULL, col, &cash, 0);
        return;
      }
      genPolygon(&sprite, &texture, col, &cash, 1);
      tm->addCache(tmp, &cash);
      readTexture(&cmd, &sprite, &texture);
      return;
    }

  }
  else // No Gouraud shading, use same color for all 4 vertices
  {
    if (sprite.w > 0 && sprite.h > 0)
    {
      SetVdp1Source(tm, cmd);
      if (tm->isCached(tmp, &cash)) {
        genPolygon(&sprite, NULL, NULL, &cash, 0);
        return;
      }
      genPolygon(&sprite, &texture, NULL, &cash, 1);
      tm->addCache(tmp, &cash);
      readTexture(&cmd, &sprite, &texture);
    }
  }

}

void Vdp1Renderer::ScaledSpriteDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer) {
  vdp1_probe.scaled++;
  vdp1cmd_struct cmd;
  YglSprite sprite;
  CharTexture texture;
  TextureCache cash;
  u64 tmp;
  s16 rw = 0, rh = 0;
  s16 x, y;
  u16 CMDPMOD;
  u16 color2;
  float col[4 * 4];
  int i;

  Vdp1ReadCommand(&cmd, Vdp1Regs->addr, Vdp1RamRender);
  if (cmd.CMDSIZE == 0) {
    return; // BAD Command
  }

  sprite.dst = 0;
  sprite.blendmode = VDP1_COLOR_CL_REPLACE;
  sprite.linescreen = 0;

  if ((cmd.CMDYA & 0x1000)) cmd.CMDYA |= 0xE000; else cmd.CMDYA &= ~(0xE000);
  if ((cmd.CMDYC & 0x1000)) cmd.CMDYC |= 0xE000; else cmd.CMDYC &= ~(0xE000);
  if ((cmd.CMDYB & 0x1000)) cmd.CMDYB |= 0xE000; else cmd.CMDYB &= ~(0xE000);
  if ((cmd.CMDYD & 0x1000)) cmd.CMDYD |= 0xE000; else cmd.CMDYD &= ~(0xE000);

  x = cmd.CMDXA + Vdp1Regs->localX;
  y = cmd.CMDYA + Vdp1Regs->localY;
  sprite.w = ((cmd.CMDSIZE >> 8) & 0x3F) * 8;
  sprite.h = cmd.CMDSIZE & 0xFF;
  sprite.flip = (cmd.CMDCTRL & 0x30) >> 4;

  // Setup Zoom Point
  switch ((cmd.CMDCTRL & 0xF00) >> 8)
  {
  case 0x0: // Only two coordinates
    rw = cmd.CMDXC - x + Vdp1Regs->localX;
    rh = cmd.CMDYC - y + Vdp1Regs->localY;
    if (rw > 0) { rw += 1; }
    else { x += 1; }
    if (rh > 0) { rh += 1; }
    else { y += 1; }
    break;
  case 0x5: // Upper-left
    rw = cmd.CMDXB + 1;
    rh = cmd.CMDYB + 1;
    break;
  case 0x6: // Upper-Center
    rw = cmd.CMDXB;
    rh = cmd.CMDYB;
    x = x - rw / 2;
    rw++;
    rh++;
    break;
  case 0x7: // Upper-Right
    rw = cmd.CMDXB;
    rh = cmd.CMDYB;
    x = x - rw;
    rw++;
    rh++;
    break;
  case 0x9: // Center-left
    rw = cmd.CMDXB;
    rh = cmd.CMDYB;
    y = y - rh / 2;
    rw++;
    rh++;
    break;
  case 0xA: // Center-center
    rw = cmd.CMDXB;
    rh = cmd.CMDYB;
    x = x - rw / 2;
    y = y - rh / 2;
    rw++;
    rh++;
    break;
  case 0xB: // Center-right
    rw = cmd.CMDXB;
    rh = cmd.CMDYB;
    x = x - rw;
    y = y - rh / 2;
    rw++;
    rh++;
    break;
  case 0xD: // Lower-left
    rw = cmd.CMDXB;
    rh = cmd.CMDYB;
    y = y - rh;
    rw++;
    rh++;
    break;
  case 0xE: // Lower-center
    rw = cmd.CMDXB;
    rh = cmd.CMDYB;
    x = x - rw / 2;
    y = y - rh;
    rw++;
    rh++;
    break;
  case 0xF: // Lower-right
    rw = cmd.CMDXB;
    rh = cmd.CMDYB;
    x = x - rw;
    y = y - rh;
    rw++;
    rh++;
    break;
  default: break;
  }

  sprite.vertices[0] = (int)((float)x * vdp1wratio);
  sprite.vertices[1] = (int)((float)y * vdp1hratio);
  sprite.vertices[2] = (int)((float)(x + rw) * vdp1wratio);
  sprite.vertices[3] = (int)((float)y * vdp1hratio);
  sprite.vertices[4] = (int)((float)(x + rw) * vdp1wratio);
  sprite.vertices[5] = (int)((float)(y + rh) * vdp1hratio);
  sprite.vertices[6] = (int)((float)x * vdp1wratio);
  sprite.vertices[7] = (int)((float)(y + rh) * vdp1hratio);

  tmp = cmd.CMDSRCA;
  tmp <<= 16;
  tmp |= cmd.CMDCOLR;
  tmp <<= 16;
  tmp |= cmd.CMDSIZE;
  tmp <<= 16;
  tmp |= cmd.CMDPMOD;

  CMDPMOD = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x4);
  sprite.uclipmode = (CMDPMOD >> 9) & 0x03;

  sprite.priority = 8;

  // MSB
  //if ((CMDPMOD & 0x8000) != 0)
  //{
  //  tmp |= 0x00020000;
  //}

  if (IS_REPLACE(CMDPMOD)) {
    if ((CMDPMOD & 0x8000))
      //sprite.blendmode = VDP1_COLOR_CL_MESH;
      sprite.blendmode = VDP1_COLOR_CL_REPLACE;
    else {
      //if ( (CMDPMOD & 0x40) != 0) { 
      //   sprite.blendmode = VDP1_COLOR_SPD;
      //} else{
      sprite.blendmode = VDP1_COLOR_CL_REPLACE;
      //}
    }
  }
  else if (IS_DONOT_DRAW_OR_SHADOW(CMDPMOD)) {
    sprite.blendmode = VDP1_COLOR_CL_SHADOW;
  }
  else if (IS_HALF_LUMINANCE(CMDPMOD)) {
    sprite.blendmode = VDP1_COLOR_CL_HALF_LUMINANCE;
  }
  else if (IS_REPLACE_OR_HALF_TRANSPARENT(CMDPMOD)) {
    //tmp |= 0x00010000;
    sprite.blendmode = VDP1_COLOR_CL_GROW_HALF_TRANSPARENT;
  }
  if (IS_MESH(CMDPMOD)) {
    //tmp |= 0x00010000;
    sprite.blendmode = VDP1_COLOR_CL_MESH;
  }




  if ((CMDPMOD & 4))
  {
    for (i = 0; i < 4; i++)
    {
      color2 = T1ReadWord(Vdp1RamRender, (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x1C) << 3) + (i << 1));
      col[(i << 2) + 0] = (float)((color2 & 0x001F)) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 1] = (float)((color2 & 0x03E0) >> 5) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 2] = (float)((color2 & 0x7C00) >> 10) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 3] = 1.0f;
    }

    if (sprite.w > 0 && sprite.h > 0)
    {

      SetVdp1Source(tm, cmd);

      if (tm->isCached(tmp, &cash)) {
        genPolygon(&sprite, NULL, col, &cash, 0);
        return;
      }
      genPolygon(&sprite, &texture, col, &cash, 1);
      tm->addCache(tmp, &cash);
      readTexture(&cmd, &sprite, &texture);

      /*
            if (1 == YglIsCached(_Ygl->texture_manager, tmp, &cash))
            {
              YglCacheQuadGrowShading(&sprite, col, &cash);
              return;
            }

            YglQuadGrowShading(&sprite, &texture, col, &cash);
            YglCacheAdd(_Ygl->texture_manager, tmp, &cash);
            Vdp1ReadTexture(&cmd, &sprite, &texture);
      */
      return;
    }


  }
  else // No Gouraud shading, use same color for all 4 vertices
  {

    if (sprite.w > 0 && sprite.h > 0)
    {

      SetVdp1Source(tm, cmd);

      if (tm->isCached(tmp, &cash)) {
        genPolygon(&sprite, NULL, NULL, &cash, 0);
        return;
      }
      genPolygon(&sprite, &texture, NULL, &cash, 1);
      tm->addCache(tmp, &cash);
      readTexture(&cmd, &sprite, &texture);
      /*
            if (1 == YglIsCached(_Ygl->texture_manager, tmp, &cash))
            {
              YglCacheQuadGrowShading(&sprite, NULL, &cash);
              return;
            }

            YglQuadGrowShading(&sprite, &texture, NULL, &cash);
            YglCacheAdd(_Ygl->texture_manager, tmp, &cash);
            Vdp1ReadTexture(&cmd, &sprite, &texture);
      */
    }

  }

}

void Vdp1Renderer::DistortedSpriteDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer) {
  vdp1_probe.distorted++;

  vdp1cmd_struct cmd;
  YglSprite sprite;
  CharTexture texture;
  TextureCache cash;
  u64 tmp;
  u16 color2;
  int i;
  float col[4 * 4];
  int isSquare;

  Vdp1ReadCommand(&cmd, Vdp1Regs->addr, Vdp1RamRender);
  if (cmd.CMDSIZE == 0) {
    return; // BAD Command
  }

  sprite.blendmode = VDP1_COLOR_CL_REPLACE;
  sprite.linescreen = 0;
  sprite.dst = 1;
  sprite.w = ((cmd.CMDSIZE >> 8) & 0x3F) * 8;
  sprite.h = cmd.CMDSIZE & 0xFF;
  sprite.cor = 0;
  sprite.cog = 0;
  sprite.cob = 0;

  // ??? sakatuku2 new scene bug ???
  if (sprite.h != 0 && sprite.w == 0) {
    sprite.w = 1;
    sprite.h = 1;
  }

  sprite.flip = (cmd.CMDCTRL & 0x30) >> 4;

  if ((cmd.CMDYA & 0x1000)) cmd.CMDYA |= 0xE000; else cmd.CMDYA &= ~(0xE000);
  if ((cmd.CMDYC & 0x1000)) cmd.CMDYC |= 0xE000; else cmd.CMDYC &= ~(0xE000);
  if ((cmd.CMDYB & 0x1000)) cmd.CMDYB |= 0xE000; else cmd.CMDYB &= ~(0xE000);
  if ((cmd.CMDYD & 0x1000)) cmd.CMDYD |= 0xE000; else cmd.CMDYD &= ~(0xE000);

  if ((cmd.CMDXA & 0x1000)) cmd.CMDXA |= 0xE000; else cmd.CMDXA &= ~(0xE000);
  if ((cmd.CMDXC & 0x1000)) cmd.CMDXC |= 0xE000; else cmd.CMDXC &= ~(0xE000);
  if ((cmd.CMDXB & 0x1000)) cmd.CMDXB |= 0xE000; else cmd.CMDXB &= ~(0xE000);
  if ((cmd.CMDXD & 0x1000)) cmd.CMDXD |= 0xE000; else cmd.CMDXD &= ~(0xE000);

  sprite.vertices[0] = (s16)cmd.CMDXA;
  sprite.vertices[1] = (s16)cmd.CMDYA;
  sprite.vertices[2] = (s16)cmd.CMDXB;
  sprite.vertices[3] = (s16)cmd.CMDYB;
  sprite.vertices[4] = (s16)cmd.CMDXC;
  sprite.vertices[5] = (s16)cmd.CMDYC;
  sprite.vertices[6] = (s16)cmd.CMDXD;
  sprite.vertices[7] = (s16)cmd.CMDYD;
#if 0
  isSquare = 0;
#else

  if (sprite.vertices[1] == sprite.vertices[3] &&
    sprite.vertices[3] == sprite.vertices[5] &&
    sprite.vertices[5] == sprite.vertices[7]) {
    sprite.vertices[5] += 1;
    sprite.vertices[7] += 1;
  }
  else {

    isSquare = 1;

    for (i = 0; i < 3; i++) {
      float dx = sprite.vertices[((i + 1) << 1) + 0] - sprite.vertices[((i + 0) << 1) + 0];
      float dy = sprite.vertices[((i + 1) << 1) + 1] - sprite.vertices[((i + 0) << 1) + 1];
      if ((dx <= 1.0f && dx >= -1.0f) && (dy <= 1.0f && dy >= -1.0f)) {
        isSquare = 0;
        break;
      }

      float d2x = sprite.vertices[(((i + 2) & 0x3) << 1) + 0] - sprite.vertices[((i + 1) << 1) + 0];
      float d2y = sprite.vertices[(((i + 2) & 0x3) << 1) + 1] - sprite.vertices[((i + 1) << 1) + 1];
      if ((d2x <= 1.0f && d2x >= -1.0f) && (d2y <= 1.0f && d2y >= -1.0f)) {
        isSquare = 0;
        break;
      }

      float dot = dx * d2x + dy * d2y;
      if (dot > EPSILON || dot < -EPSILON) {
        isSquare = 0;
        break;
      }
    }

    if (isSquare) {
      float minx;
      float miny;
      int lt_index;

      sprite.dst = 0;

      // find upper left opsition
      minx = 65535.0f;
      miny = 65535.0f;
      lt_index = -1;
      for (i = 0; i < 4; i++) {
        if (sprite.vertices[(i << 1) + 0] <= minx && sprite.vertices[(i << 1) + 1] <= miny) {
          minx = sprite.vertices[(i << 1) + 0];
          miny = sprite.vertices[(i << 1) + 1];
          lt_index = i;
        }
      }

      for (i = 0; i < 4; i++) {
        if (i != lt_index) {
          float nx;
          float ny;
          // vectorize
          float dx = sprite.vertices[(i << 1) + 0] - sprite.vertices[((lt_index) << 1) + 0];
          float dy = sprite.vertices[(i << 1) + 1] - sprite.vertices[((lt_index) << 1) + 1];

          // normalize
          float len = fabsf(sqrtf(dx*dx + dy * dy));
          if (len <= EPSILON) {
            continue;
          }
          nx = dx / len;
          ny = dy / len;
          if (nx >= EPSILON) nx = 1.0f; else nx = 0.0f;
          if (ny >= EPSILON) ny = 1.0f; else ny = 0.0f;

          // expand vertex
          sprite.vertices[(i << 1) + 0] += nx;
          sprite.vertices[(i << 1) + 1] += ny;
        }
      }
    }
  }
#if 0
  // Line Polygon
  if ((sprite.vertices[1] == sprite.vertices[3]) &&
    (sprite.vertices[3] == sprite.vertices[5]) &&
    (sprite.vertices[5] == sprite.vertices[7])) {
    sprite.vertices[5] += 1;
    sprite.vertices[7] += 1;
    isSquare = 1;
  }
  // Line Polygon
  if ((sprite.vertices[0] == sprite.vertices[2]) &&
    (sprite.vertices[2] == sprite.vertices[4]) &&
    (sprite.vertices[4] == sprite.vertices[6])) {
    sprite.vertices[4] += 1;
    sprite.vertices[6] += 1;
    isSquare = 1;
  }
#endif
#endif


  sprite.vertices[0] = (sprite.vertices[0] + Vdp1Regs->localX) * vdp1wratio;
  sprite.vertices[1] = (sprite.vertices[1] + Vdp1Regs->localY) * vdp1hratio;
  sprite.vertices[2] = (sprite.vertices[2] + Vdp1Regs->localX) * vdp1wratio;
  sprite.vertices[3] = (sprite.vertices[3] + Vdp1Regs->localY) * vdp1hratio;
  sprite.vertices[4] = (sprite.vertices[4] + Vdp1Regs->localX) * vdp1wratio;
  sprite.vertices[5] = (sprite.vertices[5] + Vdp1Regs->localY) * vdp1hratio;
  sprite.vertices[6] = (sprite.vertices[6] + Vdp1Regs->localX) * vdp1wratio;
  sprite.vertices[7] = (sprite.vertices[7] + Vdp1Regs->localY) * vdp1hratio;


  tmp = cmd.CMDSRCA;
  tmp <<= 16;
  tmp |= cmd.CMDCOLR;
  tmp <<= 16;
  tmp |= cmd.CMDSIZE;
  tmp <<= 16;
  tmp |= cmd.CMDPMOD;

  sprite.priority = 8;

  sprite.uclipmode = (cmd.CMDPMOD >> 9) & 0x03;

  // MSB
  //if ((cmd.CMDPMOD & 0x8000) != 0)
  //{
    //tmp |= 0x00020000;
  //}

  if (IS_REPLACE(cmd.CMDPMOD)) {
    //if ((CMDPMOD & 0x40) != 0) {
    //  sprite.blendmode = VDP1_COLOR_SPD;
    //}
    //else{
    sprite.blendmode = VDP1_COLOR_CL_REPLACE;
    //}
  }
  else if (IS_DONOT_DRAW_OR_SHADOW(cmd.CMDPMOD)) {
    sprite.blendmode = VDP1_COLOR_CL_SHADOW;
  }
  else if (IS_HALF_LUMINANCE(cmd.CMDPMOD)) {
    sprite.blendmode = VDP1_COLOR_CL_HALF_LUMINANCE;
  }
  else if (IS_REPLACE_OR_HALF_TRANSPARENT(cmd.CMDPMOD)) {
    //tmp |= 0x00010000;
    sprite.blendmode = VDP1_COLOR_CL_GROW_HALF_TRANSPARENT;
  }
  if (IS_MESH(cmd.CMDPMOD)) {
    //tmp |= 0x00010000;
    sprite.blendmode = VDP1_COLOR_CL_MESH;
  }


  // Check if the Gouraud shading bit is set and the color mode is RGB
  if ((cmd.CMDPMOD & 4))
  {
    for (i = 0; i < 4; i++)
    {
      color2 = T1ReadWord(Vdp1RamRender, (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x1C) << 3) + (i << 1));
      col[(i << 2) + 0] = (float)((color2 & 0x001F)) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 1] = (float)((color2 & 0x03E0) >> 5) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 2] = (float)((color2 & 0x7C00) >> 10) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 3] = 1.0f;
    }

    SetVdp1Source(tm, cmd);

    if (tm->isCached(tmp, &cash)) {
      genPolygon(&sprite, NULL, col, &cash, 0);
      return;
    }
    genPolygon(&sprite, &texture, col, &cash, 1);
    tm->addCache(tmp, &cash);
    readTexture(&cmd, &sprite, &texture);
    return;
  }
  else // No Gouraud shading, use same color for all 4 vertices
  {
    SetVdp1Source(tm, cmd);
    if (tm->isCached(tmp, &cash)) {
      genPolygon(&sprite, NULL, NULL, &cash, 0);
      return;
    }
    genPolygon(&sprite, &texture, NULL, &cash, 1);
    tm->addCache(tmp, &cash);
    readTexture(&cmd, &sprite, &texture);
  }
  return;

}

void Vdp1Renderer::SystemClipping(u8 * ram, Vdp1 * regs) {

  YglSprite sprite = {};

  Vdp1Regs->systemclipX1 = 0;
  Vdp1Regs->systemclipY1 = 0;
  Vdp1Regs->systemclipX2 = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x14);
  Vdp1Regs->systemclipY2 = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x16);

  sprite.vertices[0] = (s16)(Vdp1Regs->systemclipX1) * vdp1wratio;
  sprite.vertices[1] = (s16)(Vdp1Regs->systemclipY1) * vdp1hratio;
  sprite.vertices[2] = (s16)(Vdp1Regs->systemclipX2 + 1) * vdp1wratio;
  sprite.vertices[3] = (s16)(Vdp1Regs->systemclipY1) * vdp1hratio;
  sprite.vertices[4] = (s16)(Vdp1Regs->systemclipX2 + 1) * vdp1wratio;
  sprite.vertices[5] = (s16)(Vdp1Regs->systemclipY2 + 1) * vdp1hratio;
  sprite.vertices[6] = (s16)Vdp1Regs->systemclipX1 * vdp1wratio;
  sprite.vertices[7] = (s16)(Vdp1Regs->systemclipY2 + 1) * vdp1hratio;
  sprite.blendmode = VDP1_SYSTEM_CLIP;
  genPolygon(&sprite, NULL, NULL, NULL, 0);

  sprite.vertices[0] = (s16)(Vdp1Regs->userclipX1) * vdp1wratio;
  sprite.vertices[1] = (s16)(Vdp1Regs->userclipY1) * vdp1hratio;
  sprite.vertices[2] = (s16)(Vdp1Regs->userclipX2 + 1) * vdp1wratio;
  sprite.vertices[3] = (s16)(Vdp1Regs->userclipY1) * vdp1hratio;
  sprite.vertices[4] = (s16)(Vdp1Regs->userclipX2 + 1) * vdp1wratio;
  sprite.vertices[5] = (s16)(Vdp1Regs->userclipY2 + 1) * vdp1hratio;
  sprite.vertices[6] = (s16)Vdp1Regs->userclipX1 * vdp1wratio;
  sprite.vertices[7] = (s16)(Vdp1Regs->userclipY2 + 1) * vdp1hratio;
  sprite.blendmode = VDP1_USER_CLIP;
  genPolygon(&sprite, NULL, NULL, NULL, 0);

}

void Vdp1Renderer::UserClipping(u8 * ram, Vdp1 * regs) {

  YglSprite sprite = {};

  Vdp1Regs->userclipX1 = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0xC);
  Vdp1Regs->userclipY1 = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0xE);
  Vdp1Regs->userclipX2 = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x14);
  Vdp1Regs->userclipY2 = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x16);

  sprite.vertices[0] = (s16)(Vdp1Regs->systemclipX1) * vdp1wratio;
  sprite.vertices[1] = (s16)(Vdp1Regs->systemclipY1) * vdp1hratio;
  sprite.vertices[2] = (s16)(Vdp1Regs->systemclipX2 + 1) * vdp1wratio;
  sprite.vertices[3] = (s16)(Vdp1Regs->systemclipY1) * vdp1hratio;
  sprite.vertices[4] = (s16)(Vdp1Regs->systemclipX2 + 1) * vdp1wratio;
  sprite.vertices[5] = (s16)(Vdp1Regs->systemclipY2 + 1) * vdp1hratio;
  sprite.vertices[6] = (s16)Vdp1Regs->systemclipX1 * vdp1wratio;
  sprite.vertices[7] = (s16)(Vdp1Regs->systemclipY2 + 1) * vdp1hratio;
  sprite.blendmode = VDP1_SYSTEM_CLIP;
  genPolygon(&sprite, NULL, NULL, NULL, 0);


  sprite.vertices[0] = (s16)(Vdp1Regs->userclipX1) * vdp1wratio;
  sprite.vertices[1] = (s16)(Vdp1Regs->userclipY1) * vdp1hratio;
  sprite.vertices[2] = (s16)(Vdp1Regs->userclipX2 + 1) * vdp1wratio;
  sprite.vertices[3] = (s16)(Vdp1Regs->userclipY1) * vdp1hratio;
  sprite.vertices[4] = (s16)(Vdp1Regs->userclipX2 + 1) * vdp1wratio;
  sprite.vertices[5] = (s16)(Vdp1Regs->userclipY2 + 1) * vdp1hratio;
  sprite.vertices[6] = (s16)Vdp1Regs->userclipX1 * vdp1wratio;
  sprite.vertices[7] = (s16)(Vdp1Regs->userclipY2 + 1) * vdp1hratio;
  sprite.blendmode = VDP1_USER_CLIP;
  genPolygon(&sprite, NULL, NULL, NULL, 0);


}


void Vdp1Renderer::PolygonDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer) {
  vdp1_probe.polygon++;
  u16 color;
  u16 CMDPMOD;
  u8 alpha;
  YglSprite sprite;
  CharTexture texture;
  u16 color2;
  int i;
  float col[4 * 4];
  int gouraud = 0;
  int priority = 0;
  int isSquare = 0;
  int shadow = 0;
  int normalshadow = 0;
  int colorcalc = 0;
  vdp1cmd_struct cmd;

  sprite.linescreen = 0;

  Vdp1ReadCommand(&cmd, Vdp1Regs->addr, Vdp1RamRender);

  if ((cmd.CMDYA & 0x1000)) cmd.CMDYA |= 0xE000; else cmd.CMDYA &= ~(0xE000);
  if ((cmd.CMDYC & 0x1000)) cmd.CMDYC |= 0xE000; else cmd.CMDYC &= ~(0xE000);
  if ((cmd.CMDYB & 0x1000)) cmd.CMDYB |= 0xE000; else cmd.CMDYB &= ~(0xE000);
  if ((cmd.CMDYD & 0x1000)) cmd.CMDYD |= 0xE000; else cmd.CMDYD &= ~(0xE000);

  sprite.blendmode = VDP1_COLOR_CL_REPLACE;
  sprite.dst = 0;

  sprite.vertices[0] = (s16)cmd.CMDXA;
  sprite.vertices[1] = (s16)cmd.CMDYA;
  sprite.vertices[2] = (s16)cmd.CMDXB;
  sprite.vertices[3] = (s16)cmd.CMDYB;
  sprite.vertices[4] = (s16)cmd.CMDXC;
  sprite.vertices[5] = (s16)cmd.CMDYC;
  sprite.vertices[6] = (s16)cmd.CMDXD;
  sprite.vertices[7] = (s16)cmd.CMDYD;

#ifdef PERFRAME_LOG
  if (ppfp != NULL) {
    fprintf(ppfp, "BEFORE %d,%d,%d,%d,%d,%d,%d,%d\n",
      (int)sprite.vertices[0], (int)sprite.vertices[1],
      (int)sprite.vertices[2], (int)sprite.vertices[3],
      (int)sprite.vertices[4], (int)sprite.vertices[5],
      (int)sprite.vertices[6], (int)sprite.vertices[7]
    );
  }
#endif
  isSquare = 1;

  for (i = 0; i < 3; i++) {
    float dx = sprite.vertices[((i + 1) << 1) + 0] - sprite.vertices[((i + 0) << 1) + 0];
    float dy = sprite.vertices[((i + 1) << 1) + 1] - sprite.vertices[((i + 0) << 1) + 1];
    float d2x = sprite.vertices[(((i + 2) & 0x3) << 1) + 0] - sprite.vertices[((i + 1) << 1) + 0];
    float d2y = sprite.vertices[(((i + 2) & 0x3) << 1) + 1] - sprite.vertices[((i + 1) << 1) + 1];

    float dot = dx * d2x + dy * d2y;
    if (dot >= EPSILON || dot <= -EPSILON) {
      isSquare = 0;
      break;
    }
  }

  // For gungiliffon big polygon
  if (sprite.vertices[2] - sprite.vertices[0] > 350) {
    isSquare = 1;
  }

  if (isSquare) {
    // find upper left opsition
    float minx = 65535.0f;
    float miny = 65535.0f;
    int lt_index = -1;

    sprite.dst = 0;

    for (i = 0; i < 4; i++) {
      if (sprite.vertices[(i << 1) + 0] <= minx /*&& sprite.vertices[(i << 1) + 1] <= miny*/) {

        if (minx == sprite.vertices[(i << 1) + 0]) {
          if (sprite.vertices[(i << 1) + 1] < miny) {
            minx = sprite.vertices[(i << 1) + 0];
            miny = sprite.vertices[(i << 1) + 1];
            lt_index = i;
          }
        }
        else {
          minx = sprite.vertices[(i << 1) + 0];
          miny = sprite.vertices[(i << 1) + 1];
          lt_index = i;
        }
      }
    }

    float adx = sprite.vertices[(((lt_index + 1) & 0x03) << 1) + 0] - sprite.vertices[((lt_index) << 1) + 0];
    float ady = sprite.vertices[(((lt_index + 1) & 0x03) << 1) + 1] - sprite.vertices[((lt_index) << 1) + 1];
    float bdx = sprite.vertices[(((lt_index + 2) & 0x03) << 1) + 0] - sprite.vertices[((lt_index) << 1) + 0];
    float bdy = sprite.vertices[(((lt_index + 2) & 0x03) << 1) + 1] - sprite.vertices[((lt_index) << 1) + 1];
    float cross = (adx * bdy) - (bdx * ady);

    // clockwise
    if (cross >= 0) {
      sprite.vertices[(((lt_index + 1) & 0x03) << 1) + 0] += 1;
      sprite.vertices[(((lt_index + 1) & 0x03) << 1) + 1] += 0;
      sprite.vertices[(((lt_index + 2) & 0x03) << 1) + 0] += 1;
      sprite.vertices[(((lt_index + 2) & 0x03) << 1) + 1] += 1;
      sprite.vertices[(((lt_index + 3) & 0x03) << 1) + 0] += 0;
      sprite.vertices[(((lt_index + 3) & 0x03) << 1) + 1] += 1;
    }
    // counter-clockwise
    else {
      sprite.vertices[(((lt_index + 1) & 0x03) << 1) + 0] += 0;
      sprite.vertices[(((lt_index + 1) & 0x03) << 1) + 1] += 1;
      sprite.vertices[(((lt_index + 2) & 0x03) << 1) + 0] += 1;
      sprite.vertices[(((lt_index + 2) & 0x03) << 1) + 1] += 1;
      sprite.vertices[(((lt_index + 3) & 0x03) << 1) + 0] += 1;
      sprite.vertices[(((lt_index + 3) & 0x03) << 1) + 1] += 0;
    }

  }

  sprite.vertices[0] = (sprite.vertices[0] + Vdp1Regs->localX) * vdp1wratio;
  sprite.vertices[1] = (sprite.vertices[1] + Vdp1Regs->localY) * vdp1hratio;
  sprite.vertices[2] = (sprite.vertices[2] + Vdp1Regs->localX) * vdp1wratio;
  sprite.vertices[3] = (sprite.vertices[3] + Vdp1Regs->localY) * vdp1hratio;
  sprite.vertices[4] = (sprite.vertices[4] + Vdp1Regs->localX) * vdp1wratio;
  sprite.vertices[5] = (sprite.vertices[5] + Vdp1Regs->localY) * vdp1hratio;
  sprite.vertices[6] = (sprite.vertices[6] + Vdp1Regs->localX) * vdp1wratio;
  sprite.vertices[7] = (sprite.vertices[7] + Vdp1Regs->localY) * vdp1hratio;

  color = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x6);
  CMDPMOD = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x4);
  sprite.uclipmode = (CMDPMOD >> 9) & 0x03;

  // Check if the Gouraud shading bit is set and the color mode is RGB
  if ((CMDPMOD & 4))
  {
    for (i = 0; i < 4; i++)
    {
      color2 = T1ReadWord(Vdp1RamRender, (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x1C) << 3) + (i << 1));
      col[(i << 2) + 0] = (float)((color2 & 0x001F)) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 1] = (float)((color2 & 0x03E0) >> 5) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 2] = (float)((color2 & 0x7C00) >> 10) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 3] = 1.0f;
    }
    gouraud = 1;
  }

  if (color & 0x8000)
    priority = fixVdp2Regs->PRISA & 0x7;
  else
  {
    Vdp1ProcessSpritePixel(fixVdp2Regs->SPCTL & 0xF, &color, &shadow, &normalshadow, &priority, &colorcalc);
#ifdef WORDS_BIGENDIAN
    priority = ((u8 *)&fixVdp2Regs->PRISA)[priority ^ 1] & 0x7;
#else
    priority = ((u8 *)&fixVdp2Regs->PRISA)[priority] & 0x7;
#endif
  }


  sprite.priority = 8;
  sprite.w = 1;
  sprite.h = 1;
  sprite.flip = 0;
  sprite.cor = 0x00;
  sprite.cog = 0x00;
  sprite.cob = 0x00;

  int spd = ((CMDPMOD & 0x40) != 0);

#if 0
  // Pallet mode
  if (IS_REPLACE(CMDPMOD) && color == 0)
  {
    if (spd) {
      sprite.blendmode = VDP1_COLOR_SPD;
    }

    YglQuadGrowShading(&sprite, &texture, NULL, NULL);
    alpha = 0x0;
    alpha |= priority;
    *texture.textdata = SAT2YAB1(alpha, color);
    return;
  }

  // RGB mode
  if (color & 0x8000) {

    if (spd) {
      sprite.blendmode = VDP1_COLOR_SPD;
    }

    int vdp1spritetype = fixVdp2Regs->SPCTL & 0xF;
    if (color != 0x8000 || vdp1spritetype < 2 || (vdp1spritetype < 8 && !(fixVdp2Regs->SPCTL & 0x10))) {
    }
    else {
      YglQuadGrowShading(&sprite, &texture, NULL, NULL);
      alpha = 0;
      alpha |= priority;
      *texture.textdata = SAT2YAB1(alpha, color);
      return;
    }
  }

#endif

  alpha = 0xF8;
  if (IS_REPLACE(CMDPMOD)) {
    // hard/vdp1/hon/p06_35.htm#6_35
    //if ((CMDPMOD & 0x40) != 0) {
    sprite.blendmode = VDP1_COLOR_SPD;
    //}
    //else {
    //  alpha = 0xF8;
    //}
  }
  else if (IS_DONOT_DRAW_OR_SHADOW(CMDPMOD)) {
    alpha = 0xF8;
    sprite.blendmode = VDP1_COLOR_CL_SHADOW;
  }
  else if (IS_HALF_LUMINANCE(CMDPMOD)) {
    alpha = 0xF8;
    sprite.blendmode = VDP1_COLOR_CL_HALF_LUMINANCE;
  }
  else if (IS_REPLACE_OR_HALF_TRANSPARENT(CMDPMOD)) {
    alpha = 0x80;
    sprite.blendmode = VDP1_COLOR_CL_GROW_HALF_TRANSPARENT;
  }

  if (IS_MESH(CMDPMOD)) {
    alpha = 0x80;
    sprite.blendmode = VDP1_COLOR_CL_MESH; // zzzz
  }

  if (gouraud == 1)
  {
    genPolygon(&sprite, &texture, col, NULL, 0);
  }
  else {
    genPolygon(&sprite, &texture, NULL, NULL, 0);
  }

  Vdp1ReadCommand(&cmd, Vdp1Regs->addr, Vdp1RamRender);
  *texture.textdata = readPolygonColor(&cmd);

}

/* Build-time text collector entry (no renderer instance): same two texts the
   clear pipeline compiles. */
extern "C" void VkDumpClearShaderTextsForBuild(void) {
  const std::string hdr = "#version 450\n";
  std::string v = hdr + VkShaderTexts::clearVertex();
  std::string f = hdr + VkShaderTexts::clearFrag();
  VkShaderAotDumpText(VKSC_VERTEX, v.c_str(), v.size());
  VkShaderAotDumpText(VKSC_FRAGMENT, f.c_str(), f.size());
}

void Vdp1Renderer::dumpShaderTexts() {
  const std::string hdr = get_shader_header();
  std::string v = hdr + VkShaderTexts::clearVertex();
  std::string f = hdr + VkShaderTexts::clearFrag();
  VkShaderAotDumpText(VKSC_VERTEX, v.c_str(), v.size());
  VkShaderAotDumpText(VKSC_FRAGMENT, f.c_str(), f.size());
}

void Vdp1Renderer::genClearPipeline() {

  VkDevice device = vulkan->getDevice();

  std::vector<Vertex> vertices;

  Vertex a(glm::vec4(-1.0f, -1.0f, 0.0f, 1.0f), glm::vec4(0.0f, 0.0f, 0.0f, 0.0f), glm::vec4(0.0f, 1.0f, 0.0f, 1.0f));
  vertices.push_back(a);
  Vertex b(glm::vec4(1.0f, -1.0f, 0.0f, 1.0f), glm::vec4(0.0f, 0.0f, 0.0f, 0.0f), glm::vec4(1.0f, 1.0f, 0.0f, 1.0f));
  vertices.push_back(b);
  Vertex c(glm::vec4(1.0f, 1.0f, 0.0f, 1.0f), glm::vec4(0.0f, 0.0f, 0.0f, 0.0f), glm::vec4(1.0f, 0.0f, 0.0f, 1.0f));
  vertices.push_back(c);
  vertices.push_back(c);              /* second triangle: c, d, a */
  Vertex d(glm::vec4(-1.0f, 1.0f, 0.0f, 1.0f), glm::vec4(0.0f, 0.0f, 0.0f, 0.0f), glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
  vertices.push_back(d);
  vertices.push_back(a);

  VkDeviceSize bufferSize = sizeof(vertices[0]) * vertices.size();

  VkBuffer stagingBuffer;
  VkDeviceMemory stagingBufferMemory;
  vulkan->createBuffer(bufferSize,
    VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
    stagingBuffer, stagingBufferMemory);

  void* data;
  vkMapMemory(device, stagingBufferMemory, 0, bufferSize, 0, &data);
  memcpy(data, vertices.data(), (size_t)bufferSize);
  vkUnmapMemory(device, stagingBufferMemory);

  vulkan->createBuffer(bufferSize,
    VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
    _vertexBuffer, _vertexBufferMemory);

  vulkan->copyBuffer(stagingBuffer, _vertexBuffer, bufferSize);

  vkDestroyBuffer(device, stagingBuffer, nullptr);
  vkFreeMemory(device, stagingBufferMemory, nullptr);


  std::string vertexShaderName = VkShaderTexts::clearVertex();
  std::string fragmentShaderName = VkShaderTexts::clearFrag();

  bufferSize = sizeof(ClearUbo);
  vulkan->createBuffer(bufferSize,
    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
    _clearUniformBuffer, _clearUniformBufferMemory);

  VkDescriptorSetLayoutBinding uboLayoutBinding = {};
  uboLayoutBinding.binding = 0;
  uboLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
  uboLayoutBinding.descriptorCount = 1;
  uboLayoutBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  uboLayoutBinding.pImmutableSamplers = nullptr; // Optional

  std::array<VkDescriptorSetLayoutBinding, 1> bindings = {
    uboLayoutBinding
  };

  VkDescriptorSetLayoutCreateInfo layoutInfo = {};
  layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  layoutInfo.bindingCount = static_cast<uint32_t>(bindings.size());
  layoutInfo.pBindings = bindings.data();

  if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &_descriptorSetLayout) != VK_SUCCESS) {
    throw std::runtime_error("failed to create descriptor set layout!");
  }

  std::array<VkDescriptorPoolSize, 1> poolSizes = {};
  poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
  poolSizes[0].descriptorCount = 1;

  VkDescriptorPoolCreateInfo poolInfo = {};
  poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
  poolInfo.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
  poolInfo.pPoolSizes = poolSizes.data();
  poolInfo.maxSets = 1;

  if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &_descriptorPool) != VK_SUCCESS) {
    throw std::runtime_error("failed to create descriptor pool!");
  }

  VkDescriptorSetLayout layouts[] = { _descriptorSetLayout };
  VkDescriptorSetAllocateInfo allocInfo = {};
  allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
  allocInfo.descriptorPool = _descriptorPool;
  allocInfo.descriptorSetCount = 1;
  allocInfo.pSetLayouts = layouts;

  if (vkAllocateDescriptorSets(device, &allocInfo, &_descriptorSet) != VK_SUCCESS) {
    throw std::runtime_error("failed to allocate descriptor set!");
  }

  /* The clear pass runs before everything else, so its two static shaders are
     on the first-frame path: take them from the prebuilt table when possible,
     like the pipeline and framebuffer shaders. */
  const string clearVert = get_shader_header() + vertexShaderName;
  const string clearFrag = get_shader_header() + fragmentShaderName;

  const uint32_t * vertSpirv = NULL;
  uint32_t vertWords = 0;
  std::vector<uint32_t> vertData;
  if (VkShaderAotFind(VKSC_VERTEX, clearVert.c_str(), clearVert.size(),
                      &vertSpirv, &vertWords) == 0) {
    long long compiled_ms = 0;
    if (VkShaderCompileToSpirv(VKSC_VERTEX, clearVert, "clear vertex", &vertData,
                               &compiled_ms) == 0) {
      throw std::runtime_error("failed to create shader module!");
    }
    LOGI("shader clear vertex compiled in %lld ms", compiled_ms);
    vertSpirv = vertData.data();
    vertWords = (uint32_t)vertData.size();
  }

  VkShaderModuleCreateInfo createInfo = {};
  createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  createInfo.codeSize = vertWords * sizeof(uint32_t);
  createInfo.pCode = vertSpirv;
  if (vkCreateShaderModule(device, &createInfo, nullptr, &_vertShaderModule) != VK_SUCCESS) {
    throw std::runtime_error("failed to create shader module!");
  }

  const uint32_t * fragSpirv = NULL;
  uint32_t fragWords = 0;
  std::vector<uint32_t> fshaderData;
  if (VkShaderAotFind(VKSC_FRAGMENT, clearFrag.c_str(), clearFrag.size(),
                      &fragSpirv, &fragWords) == 0) {
    long long compiled_ms = 0;
    if (VkShaderCompileToSpirv(VKSC_FRAGMENT, clearFrag, "clear fragment", &fshaderData,
                               &compiled_ms) == 0) {
      throw std::runtime_error("failed to create shader module!");
    }
    LOGI("shader clear fragment compiled in %lld ms", compiled_ms);
    fragSpirv = fshaderData.data();
    fragWords = (uint32_t)fshaderData.size();
  }

  VkShaderModuleCreateInfo fcreateInfo = {};
  fcreateInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  fcreateInfo.codeSize = fragWords * sizeof(uint32_t);
  fcreateInfo.pCode = fragSpirv;
  if (vkCreateShaderModule(device, &fcreateInfo, nullptr, &_fragShaderModule) != VK_SUCCESS) {
    throw std::runtime_error("failed to create shader module!");
  }


  VkRect2D render_area{};
  render_area.offset.x = 0;
  render_area.offset.y = 0;
  render_area.extent.width = width;
  render_area.extent.height = height;


  VkViewport viewport = {};
  VkRect2D scissor = {};
  VkPipelineViewportStateCreateInfo viewportState = {};
  VkPipelineRasterizationStateCreateInfo rasterizer = {};
  VkPipelineMultisampleStateCreateInfo multisampling = {};
  VkPipelineDepthStencilStateCreateInfo depthStencil = {};
  VkPipelineColorBlendAttachmentState colorBlendAttachment = {};
  VkPipelineColorBlendStateCreateInfo colorBlending = {};

  viewport.x = 0.0f;
  viewport.y = 0.0f;
  viewport.width = (float)render_area.extent.width;
  viewport.height = (float)render_area.extent.height;
  viewport.minDepth = 0.0f;
  viewport.maxDepth = 1.0f;


  scissor.offset = { 0, 0 };
  scissor.extent = render_area.extent;


  viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
  viewportState.viewportCount = 1;
  viewportState.pViewports = &viewport;
  viewportState.scissorCount = 1;
  viewportState.pScissors = &scissor;


  rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
  rasterizer.depthClampEnable = VK_FALSE;
  rasterizer.rasterizerDiscardEnable = VK_FALSE;
  rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
  rasterizer.lineWidth = 1.0f;

  //rasterizer.cullMode = VK_CULL_MODE_BACK_BIT;
  //rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;

  rasterizer.cullMode = VK_CULL_MODE_NONE;
  rasterizer.frontFace = VK_FRONT_FACE_CLOCKWISE;

  rasterizer.depthBiasEnable = VK_FALSE;
  rasterizer.depthBiasConstantFactor = 0.0f; // Optional
  rasterizer.depthBiasClamp = 0.0f; // Optional
  rasterizer.depthBiasSlopeFactor = 0.0f; // Optional

  multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  multisampling.sampleShadingEnable = VK_FALSE;
  multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  multisampling.minSampleShading = 1.0f; // Optional
  multisampling.pSampleMask = nullptr; // Optional
  multisampling.alphaToCoverageEnable = VK_FALSE; // Optional
  multisampling.alphaToOneEnable = VK_FALSE; // Optional

  depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  depthStencil.depthTestEnable = VK_FALSE;
  depthStencil.depthWriteEnable = VK_FALSE;
  depthStencil.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL; // VK_COMPARE_OP_LESS;
  depthStencil.depthBoundsTestEnable = VK_FALSE;
  depthStencil.minDepthBounds = 0.0f; // Optional
  depthStencil.maxDepthBounds = 1.0f; // Optional
  depthStencil.stencilTestEnable = VK_TRUE;
  depthStencil.back.compareOp = VK_COMPARE_OP_ALWAYS;
  depthStencil.back.failOp = VK_STENCIL_OP_REPLACE;
  depthStencil.back.depthFailOp = VK_STENCIL_OP_REPLACE;
  depthStencil.back.passOp = VK_STENCIL_OP_REPLACE;
  depthStencil.back.compareMask = 0xff;
  depthStencil.back.writeMask = 0xff;
  depthStencil.back.reference = 0;
  depthStencil.front.compareOp = VK_COMPARE_OP_ALWAYS;
  depthStencil.front.failOp = VK_STENCIL_OP_REPLACE;
  depthStencil.front.depthFailOp = VK_STENCIL_OP_REPLACE;
  depthStencil.front.passOp = VK_STENCIL_OP_REPLACE;
  depthStencil.front.compareMask = 0xff;
  depthStencil.front.writeMask = 0xff;
  depthStencil.front.reference = 0;


  colorBlendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  colorBlendAttachment.blendEnable = VK_FALSE;

  colorBlending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  colorBlending.logicOpEnable = VK_FALSE;
  colorBlending.logicOp = VK_LOGIC_OP_COPY; // Optional
  colorBlending.attachmentCount = 1;
  colorBlending.pAttachments = &colorBlendAttachment;
  colorBlending.blendConstants[0] = 0.0f; // Optional
  colorBlending.blendConstants[1] = 0.0f; // Optional
  colorBlending.blendConstants[2] = 0.0f; // Optional
  colorBlending.blendConstants[3] = 0.0f; // Optional

  VkDynamicState dynamicStates[] = {
    VK_DYNAMIC_STATE_VIEWPORT,
    VK_DYNAMIC_STATE_SCISSOR,
  };

  VkPipelineDynamicStateCreateInfo dynamicState = {};
  dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dynamicState.dynamicStateCount = 2; // 2;
  dynamicState.pDynamicStates = dynamicStates; // dynamicStates;

  VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
  pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  pipelineLayoutInfo.pushConstantRangeCount = 0; // Optional
  pipelineLayoutInfo.pPushConstantRanges = nullptr; // Optional
  pipelineLayoutInfo.setLayoutCount = 1;
  pipelineLayoutInfo.pSetLayouts = &_descriptorSetLayout;

  if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &_pipelineLayout) != VK_SUCCESS) {
    throw std::runtime_error("failed to create pipeline layout!");
  }


  VkDescriptorBufferInfo bufferInfo = {};
  bufferInfo.buffer = _clearUniformBuffer;
  bufferInfo.offset = 0;
  bufferInfo.range = sizeof(ClearUbo);

  std::array<VkWriteDescriptorSet, 1> descriptorWrites = {};

  descriptorWrites[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
  descriptorWrites[0].dstSet = _descriptorSet;
  descriptorWrites[0].dstBinding = 0;
  descriptorWrites[0].dstArrayElement = 0;
  descriptorWrites[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
  descriptorWrites[0].descriptorCount = 1;
  descriptorWrites[0].pBufferInfo = &bufferInfo;

  vkUpdateDescriptorSets(device, static_cast<uint32_t>(descriptorWrites.size()), descriptorWrites.data(), 0, nullptr);


  VkPipelineShaderStageCreateInfo vertShaderStageInfo = {};
  vertShaderStageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  vertShaderStageInfo.stage = VK_SHADER_STAGE_VERTEX_BIT;
  vertShaderStageInfo.module = _vertShaderModule;
  vertShaderStageInfo.pName = "main";

  VkPipelineShaderStageCreateInfo fragShaderStageInfo = {};
  fragShaderStageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  fragShaderStageInfo.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  fragShaderStageInfo.module = _fragShaderModule;
  fragShaderStageInfo.pName = "main";

  VkPipelineShaderStageCreateInfo shaderStages[] = { vertShaderStageInfo, fragShaderStageInfo };

  VkPipelineVertexInputStateCreateInfo vertexInputInfo = {};
  vertexInputInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
  vertexInputInfo.vertexBindingDescriptionCount = 0;
  vertexInputInfo.pVertexBindingDescriptions = nullptr; // Optional
  vertexInputInfo.vertexAttributeDescriptionCount = 0;
  vertexInputInfo.pVertexAttributeDescriptions = nullptr; // Optional

  VkPipelineInputAssemblyStateCreateInfo inputAssembly = {};
  inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
  inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  inputAssembly.primitiveRestartEnable = VK_FALSE;

  auto bindingDescription = Vertex::getBindingDescription();
  auto attributeDescriptions = Vertex::getAttributeDescriptions();

  vertexInputInfo.vertexBindingDescriptionCount = 1;
  vertexInputInfo.vertexAttributeDescriptionCount = static_cast<uint32_t>(attributeDescriptions.size());
  vertexInputInfo.pVertexBindingDescriptions = &bindingDescription;
  vertexInputInfo.pVertexAttributeDescriptions = attributeDescriptions.data();


  VkGraphicsPipelineCreateInfo pipelineInfo = {};
  pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  pipelineInfo.stageCount = 2;
  pipelineInfo.pStages = shaderStages;
  pipelineInfo.pVertexInputState = &vertexInputInfo;
  pipelineInfo.pInputAssemblyState = &inputAssembly;
  pipelineInfo.pViewportState = &viewportState;
  pipelineInfo.pRasterizationState = &rasterizer;
  pipelineInfo.pMultisampleState = &multisampling;
  pipelineInfo.pDepthStencilState = &depthStencil;
  pipelineInfo.pColorBlendState = &colorBlending;
  pipelineInfo.pDynamicState = &dynamicState; // Optional
  pipelineInfo.layout = _pipelineLayout;
  pipelineInfo.renderPass = offscreenPass.renderPass;
  pipelineInfo.subpass = 0;
  pipelineInfo.basePipelineHandle = VK_NULL_HANDLE; // Optional
  pipelineInfo.basePipelineIndex = -1; // Optional

  VkPipeline graphicsPipeline;;
  {
    const double t0_ = VkGpuProf::nowMs();
    const VkResult pr_ = vkCreateGraphicsPipelines(device, yabVkPipelineCacheFor(device), 1, &pipelineInfo, nullptr, &_graphicsPipeline);
    yab_pipe_ms += VkGpuProf::nowMs() - t0_;
    yab_pipe_n++;
    (void)pr_;
  }
  if (_graphicsPipeline == VK_NULL_HANDLE) {
    throw std::runtime_error("failed to create graphics pipeline!");
  }


}

void  Vdp1Renderer::makeLinePolygon(s16 *v1, s16 *v2, float *outv) {
  float dx;
  float dy;
  float len;
  float nx;
  float ny;
  float ex;
  float ey;
  float offset;

  if (v1[0] == v2[0] && v1[1] == v2[1]) {
    outv[0] = v1[0];
    outv[1] = v1[1];
    outv[2] = v2[0];
    outv[3] = v2[1];
    outv[4] = v2[0];
    outv[5] = v2[1];
    outv[6] = v1[0];
    outv[7] = v1[1];
    return;
  }

  // vectorize;
  dx = v2[0] - v1[0];
  dy = v2[1] - v1[1];

  // normalize
  len = fabs(sqrtf((dx*dx) + (dy*dy)));
  if (len < EPSILON) {
    // fail;
    outv[0] = v1[0];
    outv[1] = v1[1];
    outv[2] = v2[0];
    outv[3] = v2[1];
    outv[4] = v2[0];
    outv[5] = v2[1];
    outv[6] = v1[0];
    outv[7] = v1[1];
    return;
  }

  nx = dx / len;
  ny = dy / len;

  // turn
  dx = ny * 0.5f;
  dy = -nx * 0.5f;

  // extend
  ex = nx * 0.5f;
  ey = ny * 0.5f;

  // offset
  offset = 0.5f;

  // triangle
  outv[0] = v1[0] - ex - dx + offset;
  outv[1] = v1[1] - ey - dy + offset;
  outv[2] = v1[0] - ex + dx + offset;
  outv[3] = v1[1] - ey + dy + offset;
  outv[4] = v2[0] + ex + dx + offset;
  outv[5] = v2[1] + ey + dy + offset;
  outv[6] = v2[0] + ex - dx + offset;
  outv[7] = v2[1] + ey - dy + offset;


}


void Vdp1Renderer::PolylineDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer) {
  vdp1_probe.polyline++;
  s16 v[8];
  float line_poygon[8];
  u16 color;
  u16 CMDPMOD;
  u8 alpha;
  YglSprite polygon;
  CharTexture texture;
  TextureCache c;
  int priority = 0;
  vdp1cmd_struct cmd;
  float col[4 * 4];
  float linecol[4 * 4];
  int gouraud = 0;
  u16 color2;
  int shadow = 0;
  int normalshadow = 0;
  int colorcalc = 0;

  polygon.blendmode = VDP1_COLOR_CL_REPLACE;
  polygon.linescreen = 0;
  polygon.dst = 0;
  v[0] = Vdp1Regs->localX + (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x0C));
  v[1] = Vdp1Regs->localY + (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x0E));
  v[2] = Vdp1Regs->localX + (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x10));
  v[3] = Vdp1Regs->localY + (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x12));
  v[4] = Vdp1Regs->localX + (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x14));
  v[5] = Vdp1Regs->localY + (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x16));
  v[6] = Vdp1Regs->localX + (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x18));
  v[7] = Vdp1Regs->localY + (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x1A));

  color = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x6);
  CMDPMOD = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x4);
  polygon.uclipmode = (CMDPMOD >> 9) & 0x03;
  polygon.cor = 0x00;
  polygon.cog = 0x00;
  polygon.cob = 0x00;

  if (color & 0x8000)
    priority = fixVdp2Regs->PRISA & 0x7;
  else
  {
    Vdp1ProcessSpritePixel(fixVdp2Regs->SPCTL & 0xF, &color, &shadow, &normalshadow, &priority, &colorcalc);
#ifdef WORDS_BIGENDIAN
    priority = ((u8 *)&fixVdp2Regs->PRISA)[priority ^ 1] & 0x7;
#else
    priority = ((u8 *)&fixVdp2Regs->PRISA)[priority] & 0x7;
#endif
  }

  polygon.priority = 8;
  polygon.w = 1;
  polygon.h = 1;
  polygon.flip = 0;

  if ((CMDPMOD & 4))
  {
    int i;
    for (i = 0; i < 4; i++)
    {
      color2 = T1ReadWord(Vdp1RamRender, (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x1C) << 3) + (i << 1));
      col[(i << 2) + 0] = (float)((color2 & 0x001F)) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 1] = (float)((color2 & 0x03E0) >> 5) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 2] = (float)((color2 & 0x7C00) >> 10) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 3] = 1.0f;
    }
    gouraud = 1;
  }

  makeLinePolygon(&v[0], &v[2], line_poygon);
  polygon.vertices[0] = line_poygon[0] * vdp1wratio;
  polygon.vertices[1] = line_poygon[1] * vdp1hratio;
  polygon.vertices[2] = line_poygon[2] * vdp1wratio;
  polygon.vertices[3] = line_poygon[3] * vdp1hratio;
  polygon.vertices[4] = line_poygon[4] * vdp1wratio;
  polygon.vertices[5] = line_poygon[5] * vdp1hratio;
  polygon.vertices[6] = line_poygon[6] * vdp1wratio;
  polygon.vertices[7] = line_poygon[7] * vdp1hratio;

  if (IS_REPLACE(CMDPMOD)) {
    polygon.blendmode = VDP1_COLOR_CL_REPLACE;
  }
  else if (IS_DONOT_DRAW_OR_SHADOW(CMDPMOD)) {
    polygon.blendmode = VDP1_COLOR_CL_SHADOW;
  }
  else if (IS_HALF_LUMINANCE(CMDPMOD)) {
    polygon.blendmode = VDP1_COLOR_CL_HALF_LUMINANCE;
  }
  else if (IS_REPLACE_OR_HALF_TRANSPARENT(CMDPMOD)) {
    polygon.blendmode = VDP1_COLOR_CL_GROW_HALF_TRANSPARENT;
  }
  if (IS_MESH(CMDPMOD)) {
    polygon.blendmode = VDP1_COLOR_CL_MESH;
  }

  if (gouraud) {
    linecol[0] = col[(0 << 2) + 0];
    linecol[1] = col[(0 << 2) + 1];
    linecol[2] = col[(0 << 2) + 2];
    linecol[3] = col[(0 << 2) + 3];
    linecol[4] = col[(0 << 2) + 0];
    linecol[5] = col[(0 << 2) + 1];
    linecol[6] = col[(0 << 2) + 2];
    linecol[7] = col[(0 << 2) + 3];
    linecol[8] = col[(1 << 2) + 0];
    linecol[9] = col[(1 << 2) + 1];
    linecol[10] = col[(1 << 2) + 2];
    linecol[11] = col[(1 << 2) + 3];
    linecol[12] = col[(1 << 2) + 0];
    linecol[13] = col[(1 << 2) + 1];
    linecol[14] = col[(1 << 2) + 2];
    linecol[15] = col[(1 << 2) + 3];
    //YglQuadGrowShading(&polygon, &texture, linecol, &c);
    genPolygon(&polygon, &texture, linecol, &c, 1);
  }
  else {
    //YglQuadGrowShading(&polygon, &texture, NULL, &c);
    genPolygon(&polygon, &texture, NULL, &c, 1);
  }

  Vdp1ReadCommand(&cmd, Vdp1Regs->addr, Vdp1RamRender);
  *texture.textdata = readPolygonColor(&cmd);

  /*
    if (color == 0)
    {
      alpha = 0;
      priority = 0;
    }
    else {
      alpha = 0xF8;
      if (CMDPMOD & 0x100)
      {
        alpha = 0x80;
      }
    }

    alpha |= priority;

    if (color & 0x8000 && (fixVdp2Regs->SPCTL & 0x20)) {
      int SPCCCS = (fixVdp2Regs->SPCTL >> 12) & 0x3;
      if (SPCCCS == 0x03) {
        int colorcl;
        int nromal_shadow;
        Vdp1ReadPriority(&cmd, &priority, &colorcl, &nromal_shadow);
        u32 talpha = 0xF8 - ((colorcl << 3) & 0xF8);
        talpha |= priority;
        *texture.textdata = SAT2YAB1(talpha, color);
      }
      else {
        alpha |= priority;
        *texture.textdata = SAT2YAB1(alpha, color);
      }
    }
    else {
      Vdp1ReadCommand(&cmd, Vdp1Regs->addr, Vdp1RamRender);
      *texture.textdata = Vdp1ReadPolygonColor(&cmd);
    }
  */


  makeLinePolygon(&v[2], &v[4], line_poygon);
  polygon.vertices[0] = line_poygon[0] * vdp1wratio;
  polygon.vertices[1] = line_poygon[1] * vdp1hratio;
  polygon.vertices[2] = line_poygon[2] * vdp1wratio;
  polygon.vertices[3] = line_poygon[3] * vdp1hratio;
  polygon.vertices[4] = line_poygon[4] * vdp1wratio;
  polygon.vertices[5] = line_poygon[5] * vdp1hratio;
  polygon.vertices[6] = line_poygon[6] * vdp1wratio;
  polygon.vertices[7] = line_poygon[7] * vdp1hratio;
  if (gouraud) {
    linecol[0] = col[(1 << 2) + 0];
    linecol[1] = col[(1 << 2) + 1];
    linecol[2] = col[(1 << 2) + 2];
    linecol[3] = col[(1 << 2) + 3];

    linecol[4] = col[(1 << 2) + 0];
    linecol[5] = col[(1 << 2) + 1];
    linecol[6] = col[(1 << 2) + 2];
    linecol[7] = col[(1 << 2) + 3];

    linecol[8] = col[(2 << 2) + 0];
    linecol[9] = col[(2 << 2) + 1];
    linecol[10] = col[(2 << 2) + 2];
    linecol[11] = col[(2 << 2) + 3];

    linecol[12] = col[(2 << 2) + 0];
    linecol[13] = col[(2 << 2) + 1];
    linecol[14] = col[(2 << 2) + 2];
    linecol[15] = col[(2 << 2) + 3];

    //YglCacheQuadGrowShading(&polygon, linecol, &c);
    genPolygon(&polygon, NULL, linecol, &c, 0);
  }
  else {
    //YglCacheQuadGrowShading(&polygon, NULL, &c);
    genPolygon(&polygon, NULL, NULL, &c, 0);
  }

  makeLinePolygon(&v[4], &v[6], line_poygon);
  polygon.vertices[0] = line_poygon[0] * vdp1wratio;
  polygon.vertices[1] = line_poygon[1] * vdp1hratio;
  polygon.vertices[2] = line_poygon[2] * vdp1wratio;
  polygon.vertices[3] = line_poygon[3] * vdp1hratio;
  polygon.vertices[4] = line_poygon[4] * vdp1wratio;
  polygon.vertices[5] = line_poygon[5] * vdp1hratio;
  polygon.vertices[6] = line_poygon[6] * vdp1wratio;
  polygon.vertices[7] = line_poygon[7] * vdp1hratio;
  if (gouraud) {
    linecol[0] = col[(2 << 2) + 0];
    linecol[1] = col[(2 << 2) + 1];
    linecol[2] = col[(2 << 2) + 2];
    linecol[3] = col[(2 << 2) + 3];
    linecol[4] = col[(2 << 2) + 0];
    linecol[5] = col[(2 << 2) + 1];
    linecol[6] = col[(2 << 2) + 2];
    linecol[7] = col[(2 << 2) + 3];
    linecol[8] = col[(3 << 2) + 0];
    linecol[9] = col[(3 << 2) + 1];
    linecol[10] = col[(3 << 2) + 2];
    linecol[11] = col[(3 << 2) + 3];
    linecol[12] = col[(3 << 2) + 0];
    linecol[13] = col[(3 << 2) + 1];
    linecol[14] = col[(3 << 2) + 2];
    linecol[15] = col[(3 << 2) + 3];
    //YglCacheQuadGrowShading(&polygon, linecol, &c);
    genPolygon(&polygon, NULL, linecol, &c, 0);
  }
  else {
    //YglCacheQuadGrowShading(&polygon, NULL, &c);
    genPolygon(&polygon, NULL, NULL, &c, 0);
  }


  if (!(v[6] == v[0] && v[7] == v[1])) {
    makeLinePolygon(&v[6], &v[0], line_poygon);
    polygon.vertices[0] = line_poygon[0] * vdp1wratio;
    polygon.vertices[1] = line_poygon[1] * vdp1hratio;
    polygon.vertices[2] = line_poygon[2] * vdp1wratio;
    polygon.vertices[3] = line_poygon[3] * vdp1hratio;
    polygon.vertices[4] = line_poygon[4] * vdp1wratio;
    polygon.vertices[5] = line_poygon[5] * vdp1hratio;
    polygon.vertices[6] = line_poygon[6] * vdp1wratio;
    polygon.vertices[7] = line_poygon[7] * vdp1hratio;
    if (gouraud) {
      linecol[0] = col[(3 << 2) + 0];
      linecol[1] = col[(3 << 2) + 1];
      linecol[2] = col[(3 << 2) + 2];
      linecol[3] = col[(3 << 2) + 3];
      linecol[4] = col[(3 << 2) + 0];
      linecol[5] = col[(3 << 2) + 1];
      linecol[6] = col[(3 << 2) + 2];
      linecol[7] = col[(3 << 2) + 3];
      linecol[8] = col[(0 << 2) + 0];
      linecol[9] = col[(0 << 2) + 1];
      linecol[10] = col[(0 << 2) + 2];
      linecol[11] = col[(0 << 2) + 3];
      linecol[12] = col[(0 << 2) + 0];
      linecol[13] = col[(0 << 2) + 1];
      linecol[14] = col[(0 << 2) + 2];
      linecol[15] = col[(0 << 2) + 3];
      //YglCacheQuadGrowShading(&polygon, linecol, &c);
      genPolygon(&polygon, NULL, linecol, &c, 0);
    }
    else {
      //YglCacheQuadGrowShading(&polygon, NULL, &c);
      genPolygon(&polygon, NULL, NULL, &c, 0);
    }
  }

}

void Vdp1Renderer::LineDraw(u8 * ram, Vdp1 * regs, u8 * back_framebuffer) {
  vdp1_probe.line++;
  s16 v[4];
  u16 color;
  u16 CMDPMOD;
  u8 alpha;
  YglSprite polygon;
  CharTexture texture;
  int priority = 0;
  float line_poygon[8];
  vdp1cmd_struct cmd;
  float col[4 * 2 * 2];
  int gouraud = 0;
  int shadow = 0;
  int normalshadow = 0;
  int colorcalc = 0;
  u16 color2;
  polygon.cor = 0x00;
  polygon.cog = 0x00;
  polygon.cob = 0x00;


  polygon.blendmode = VDP1_COLOR_CL_REPLACE;
  polygon.linescreen = 0;
  polygon.dst = 0;
  v[0] = Vdp1Regs->localX + (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x0C));
  v[1] = Vdp1Regs->localY + (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x0E));
  v[2] = Vdp1Regs->localX + (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x10));
  v[3] = Vdp1Regs->localY + (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x12));

  color = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x6);
  CMDPMOD = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x4);
  polygon.uclipmode = (CMDPMOD >> 9) & 0x03;

  if (color & 0x8000)
    priority = fixVdp2Regs->PRISA & 0x7;
  else
  {
    Vdp1ProcessSpritePixel(fixVdp2Regs->SPCTL & 0xF, &color, &shadow, &normalshadow, &priority, &colorcalc);
#ifdef WORDS_BIGENDIAN
    priority = ((u8 *)&fixVdp2Regs->PRISA)[priority ^ 1] & 0x7;
#else
    priority = ((u8 *)&fixVdp2Regs->PRISA)[priority] & 0x7;
#endif
  }

  polygon.priority = 8;

  // Check if the Gouraud shading bit is set and the color mode is RGB
  if ((CMDPMOD & 4))
  {
    int i;
    for (i = 0; i < 4; i += 2)
    {
      color2 = T1ReadWord(Vdp1RamRender, (T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0x1C) << 3) + (i << 1));
      col[(i << 2) + 0] = (float)((color2 & 0x001F)) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 1] = (float)((color2 & 0x03E0) >> 5) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 2] = (float)((color2 & 0x7C00) >> 10) / (float)(0x1F) - 0.5f;
      col[(i << 2) + 3] = 1.0f;
      col[((i + 1) << 2) + 0] = col[(i << 2) + 0];
      col[((i + 1) << 2) + 1] = col[(i << 2) + 1];
      col[((i + 1) << 2) + 2] = col[(i << 2) + 2];
      col[((i + 1) << 2) + 3] = 1.0f;
    }
    gouraud = 1;
  }


  makeLinePolygon(&v[0], &v[2], line_poygon);
  polygon.vertices[0] = line_poygon[0] * vdp1wratio;
  polygon.vertices[1] = line_poygon[1] * vdp1hratio;
  polygon.vertices[2] = line_poygon[2] * vdp1wratio;
  polygon.vertices[3] = line_poygon[3] * vdp1hratio;
  polygon.vertices[4] = line_poygon[4] * vdp1wratio;
  polygon.vertices[5] = line_poygon[5] * vdp1hratio;
  polygon.vertices[6] = line_poygon[6] * vdp1wratio;
  polygon.vertices[7] = line_poygon[7] * vdp1hratio;

  polygon.w = 1;
  polygon.h = 1;
  polygon.flip = 0;

  if (IS_REPLACE(CMDPMOD)) {
    polygon.blendmode = VDP1_COLOR_CL_REPLACE;
  }
  else if (IS_DONOT_DRAW_OR_SHADOW(CMDPMOD)) {
    polygon.blendmode = VDP1_COLOR_CL_SHADOW;
  }
  else if (IS_HALF_LUMINANCE(CMDPMOD)) {
    polygon.blendmode = VDP1_COLOR_CL_HALF_LUMINANCE;
  }
  else if (IS_REPLACE_OR_HALF_TRANSPARENT(CMDPMOD)) {
    polygon.blendmode = VDP1_COLOR_CL_GROW_HALF_TRANSPARENT;
  }
  if (IS_MESH(CMDPMOD)) {
    polygon.blendmode = VDP1_COLOR_CL_MESH;
  }

  if (gouraud == 1)
  {
    genPolygon(&polygon, &texture, col, NULL, 0);
  }
  else {
    genPolygon(&polygon, &texture, NULL, NULL, 0);
  }

  Vdp1ReadCommand(&cmd, Vdp1Regs->addr, Vdp1RamRender);
  *texture.textdata = readPolygonColor(&cmd);

}

void Vdp1Renderer::LocalCoordinate(u8 * ram, Vdp1 * regs) {
  Vdp1Regs->localX = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0xC);
  Vdp1Regs->localY = T1ReadWord(Vdp1RamRender, Vdp1Regs->addr + 0xE);
}

void Vdp1Renderer::readPriority(vdp1cmd_struct *cmd, int * priority, int * colorcl, int * normal_shadow)
{
  u8 SPCLMD = fixVdp2Regs->SPCTL;
  int sprite_register;
  u8 *sprprilist = (u8 *)&fixVdp2Regs->PRISA;
  u8 *cclist = (u8 *)&fixVdp2Regs->CCRSA;
  u16 lutPri;
  u16 *reg_src = &cmd->CMDCOLR;
  int not_lut = 1;

  // is the sprite is RGB or LUT (in fact, LUT can use bank color, we just hope it won't...)
  if ((SPCLMD & 0x20) && (cmd->CMDCOLR & 0x8000))
  {
    // RGB data, use register 0
    *priority = 0;
    *colorcl = 0;
    return;
  }

  if (((cmd->CMDPMOD >> 3) & 0x7) == 1) {
    u32 charAddr, dot, colorLut;

    *priority = 0;

    charAddr = cmd->CMDSRCA * 8;
    dot = T1ReadByte(Vdp1RamRender, charAddr & 0x7FFFF);
    colorLut = cmd->CMDCOLR * 8;
    lutPri = T1ReadWord(Vdp1RamRender, (dot >> 4) * 2 + colorLut);
    if (!(lutPri & 0x8000)) {
      not_lut = 0;
      reg_src = &lutPri;
    }
    else
      return;
  }

  {
    u8 sprite_type = SPCLMD & 0xF;
    switch (sprite_type)
    {
    case 0:
      sprite_register = (*reg_src & 0xC000) >> 14;
      *priority = sprite_register;
      *colorcl = (cmd->CMDCOLR >> 11) & 0x07;
      *normal_shadow = 0x7FE;
      if (not_lut) cmd->CMDCOLR &= 0x7FF;
      break;
    case 1:
      sprite_register = (*reg_src & 0xE000) >> 13;
      *priority = sprite_register;
      *colorcl = (cmd->CMDCOLR >> 11) & 0x03;
      *normal_shadow = 0x7FE;
      if (not_lut) cmd->CMDCOLR &= 0x7FF;
      break;
    case 2:
      sprite_register = (*reg_src >> 14) & 0x1;
      *priority = sprite_register;
      *colorcl = (cmd->CMDCOLR >> 11) & 0x07;
      *normal_shadow = 0x7FE;
      if (not_lut) cmd->CMDCOLR &= 0x7FF;
      break;
    case 3:
      sprite_register = (*reg_src & 0x6000) >> 13;
      *priority = sprite_register;
      *colorcl = ((cmd->CMDCOLR >> 11) & 0x03);
      *normal_shadow = 0x7FE;
      if (not_lut) cmd->CMDCOLR &= 0x7FF;
      break;
    case 4:
      sprite_register = (*reg_src & 0x6000) >> 13;
      *priority = sprite_register;
      *colorcl = (cmd->CMDCOLR >> 10) & 0x07;
      *normal_shadow = 0x3FE;
      if (not_lut) cmd->CMDCOLR &= 0x3FF;
      break;
    case 5:
      sprite_register = (*reg_src & 0x7000) >> 12;
      *priority = sprite_register & 0x7;
      *colorcl = (cmd->CMDCOLR >> 11) & 0x01;
      *normal_shadow = 0x7FE;
      if (not_lut) cmd->CMDCOLR &= 0x7FF;
      break;
    case 6:
      sprite_register = (*reg_src & 0x7000) >> 12;
      *priority = sprite_register;
      *colorcl = (cmd->CMDCOLR >> 10) & 0x03;
      *normal_shadow = 0x3FE;
      if (not_lut) cmd->CMDCOLR &= 0x3FF;
      break;
    case 7:
      sprite_register = (*reg_src & 0x7000) >> 12;
      *priority = sprite_register;
      *colorcl = (cmd->CMDCOLR >> 9) & 0x07;
      *normal_shadow = 0x1FE;
      if (not_lut) cmd->CMDCOLR &= 0x1FF;
      break;
    case 8:
      sprite_register = (*reg_src & 0x80) >> 7;
      *priority = sprite_register;
      *normal_shadow = 0x7E;
      *colorcl = 0;
      if (not_lut) cmd->CMDCOLR &= 0x7F;
      break;
    case 9:
      sprite_register = (*reg_src & 0x80) >> 7;
      *priority = sprite_register;;
      *colorcl = ((cmd->CMDCOLR >> 6) & 0x01);
      *normal_shadow = 0x3E;
      if (not_lut) cmd->CMDCOLR &= 0x3F;
      break;
    case 10:
      sprite_register = (*reg_src & 0xC0) >> 6;
      *priority = sprite_register;
      *colorcl = 0;
      if (not_lut) cmd->CMDCOLR &= 0x3F;
      break;
    case 11:
      sprite_register = 0;
      *priority = sprite_register;
      *colorcl = (cmd->CMDCOLR >> 6) & 0x03;
      *normal_shadow = 0x3E;
      if (not_lut) cmd->CMDCOLR &= 0x3F;
      break;
    case 12:
      sprite_register = (*reg_src & 0x80) >> 7;
      *priority = sprite_register;
      *colorcl = 0;
      *normal_shadow = 0xFE;
      if (not_lut) cmd->CMDCOLR &= 0xFF;
      break;
    case 13:
      sprite_register = (*reg_src & 0x80) >> 7;
      *priority = sprite_register;
      *colorcl = (cmd->CMDCOLR >> 6) & 0x01;
      *normal_shadow = 0xFE;
      if (not_lut) cmd->CMDCOLR &= 0xFF;
      break;
    case 14:
      sprite_register = (*reg_src & 0xC0) >> 6;
      *priority = sprite_register;
      *colorcl = 0;
      *normal_shadow = 0xFE;
      if (not_lut) cmd->CMDCOLR &= 0xFF;
      break;
    case 15:
      sprite_register = 0;
      *priority = sprite_register;
      *colorcl = ((cmd->CMDCOLR >> 6) & 0x03);
      *normal_shadow = 0xFE;
      if (not_lut) cmd->CMDCOLR &= 0xFF;
      break;
    default:
      VDP1LOG("sprite type %d not implemented\n", sprite_type);
      *priority = 0;
      *colorcl = 0;
      break;
    }
  }
}


static INLINE void maskSpritePixel(int type, u16 * pixel, int *colorcalc)
{
  switch (type)
  {
  case 0x0:
  {
    *pixel |= (*colorcalc & 0x07) << 11;
    *colorcalc = (*pixel >> 11) & 0x7;
    *pixel &= 0x7FF;
    break;
  }
  case 0x1:
  {
    *pixel |= (*colorcalc & 0x03) << 11;
    *colorcalc = (*pixel >> 11) & 0x3;
    *pixel &= 0x7FF;
    break;
  }
  case 0x2:
  {
    *pixel |= (*colorcalc & 0x07) << 11;
    *colorcalc = (*pixel >> 11) & 0x7;
    *pixel &= 0x7FF;
    break;
  }
  case 0x3:
  {
    *pixel |= (*colorcalc & 0x03) << 11;
    *colorcalc = (*pixel >> 11) & 0x3;
    *pixel &= 0x7FF;
    break;
  }
  case 0x4:
  {
    *pixel |= (*colorcalc & 0x07) << 10;
    *colorcalc = (*pixel >> 10) & 0x7;
    *pixel &= 0x3FF;
    break;
  }
  case 0x5:
  {
    *pixel |= (*colorcalc & 0x01) << 11;
    *colorcalc = (*pixel >> 11) & 0x1;
    *pixel &= 0x7FF;
    break;
  }
  case 0x6:
  {
    *pixel |= (*colorcalc & 0x03) << 10;
    *colorcalc = (*pixel >> 10) & 0x3;
    *pixel &= 0x3FF;
    break;
  }
  case 0x7:
  {
    *pixel |= (*colorcalc & 0x09) << 7;
    *colorcalc = (*pixel >> 9) & 0x7;
    *pixel &= 0x1FF;
    break;
  }
  case 0x8:
  {
    *colorcalc = 0;
    *pixel &= 0x7F;
    break;
  }
  case 0x9:
  {
    *pixel |= (*colorcalc & 0x01) << 6;
    *colorcalc = (*pixel >> 6) & 0x1;
    *pixel &= 0x3F;
    break;
  }
  case 0xA:
  {
    *colorcalc = 0;
    *pixel &= 0x3F;
    break;
  }
  case 0xB:
  {
    *pixel |= (*colorcalc & 0x03) << 6;
    *colorcalc = (*pixel >> 6) & 0x3;
    *pixel &= 0x3F;
    break;
  }
  case 0xC:
  {
    *colorcalc = 0;
    *pixel &= 0xFF;
    break;
  }
  case 0xD:
  {
    *pixel |= (*colorcalc & 0x01) << 6;
    *colorcalc = (*pixel >> 6) & 0x1;
    *pixel &= 0xFF;
    break;
  }
  case 0xE:
  {
    *colorcalc = 0;
    *pixel &= 0xFF;
    break;
  }
  case 0xF:
  {
    *pixel |= (*colorcalc & 0x03) << 6;
    *colorcalc = (*pixel >> 6) & 0x3;
    *pixel &= 0xFF;
    break;
  }
  default: break;
  }
}


void Vdp1Renderer::readTexture(vdp1cmd_struct *cmd, YglSprite *sprite, CharTexture *texture)
{
  int shadow = 0;
  int normalshadow = 0;
  int priority = 0;
  int colorcl = 0;
  int sprite_window = 0;

  int endcnt = 0;
  int nromal_shadow = 0;
  u32 talpha = 0x00; // MSB Color calcuration mode
  u32 shadow_alpha = (u8)0xF8 - (u8)0x80;
  u32 charAddr = cmd->CMDSRCA * 8;
  u32 dot;
  u8 SPD = ((cmd->CMDPMOD & 0x40) != 0);
  u8 END = ((cmd->CMDPMOD & 0x80) != 0);
  u8 MSB = ((cmd->CMDPMOD & 0x8000) != 0);
  u8 MSB_SHADOW = 0;
  u32 alpha = 0xFF;
  u8 addcolor = 0;
  int SPCCCS = (fixVdp2Regs->SPCTL >> 12) & 0x3;
  VDP1LOG("Making new sprite %08X\n", charAddr);

  if (/*fixVdp2Regs->SDCTL != 0 &&*/ MSB != 0) {
    MSB_SHADOW = 1;
    msbShadowCount[drawframe] += 1;
  }

  if ((fixVdp2Regs->SPCTL & 0x10) && // Sprite Window is enabled
    ((fixVdp2Regs->SPCTL & 0xF) >= 2 && (fixVdp2Regs->SPCTL & 0xF) < 8)) // inside sprite type
  {
    sprite_window = 1;
  }


  addcolor = ((fixVdp2Regs->CCCTL & 0x540) == 0x140);

  readPriority(cmd, &priority, &colorcl, &nromal_shadow);

  switch ((cmd->CMDPMOD >> 3) & 0x7)
  {
  case 0:
  {
    // 4 bpp Bank mode
    u32 colorBank = cmd->CMDCOLR & 0xFFF0;
    u16 i;

    for (i = 0; i < sprite->h; i++) {
      u16 j;
      j = 0;
      endcnt = 0;
      while (j < sprite->w) {
        dot = T1ReadByte(Vdp1RamRender, charAddr & 0x7FFFF);

        // Pixel 1
        if (endcnt >= 2) {
          *texture->textdata++ = 0;
        }
        else if (((dot >> 4) == 0) && !SPD) *texture->textdata++ = 0x00;
        else if (((dot >> 4) == 0x0F) && !END) {
          *texture->textdata++ = 0x00;
          endcnt++;
        }
        else if (MSB_SHADOW) {
          *texture->textdata++ = VDP1COLOR(1, 0, priority, 1, 0);
        }
        else if (((dot >> 4) | colorBank) == nromal_shadow) {
          *texture->textdata++ = VDP1COLOR(1, 0, priority, 1, 0);
        }
        else {
          int colorindex = ((dot >> 4) | colorBank);
          if ((colorindex & 0x8000) && (fixVdp2Regs->SPCTL & 0x20)) {
            *texture->textdata++ = VDP1COLOR(0, colorcl, priority, 0, VDP1COLOR16TO24(colorindex));
          }
          else {
            *texture->textdata++ = VDP1COLOR(1, colorcl, priority, 0, colorindex);
          }
        }
        j += 1;

        // Pixel 2
        if (endcnt >= 2) {
          *texture->textdata++ = 0;
        }
        else if (((dot & 0xF) == 0) && !SPD) *texture->textdata++ = 0x00;
        else if (((dot & 0xF) == 0x0F) && !END) {
          *texture->textdata++ = 0x00;
          endcnt++;
        }
        else if (MSB_SHADOW) {
          *texture->textdata++ = VDP1COLOR(1, 0, priority, 1, 0);
        }
        else if (((dot & 0xF) | colorBank) == nromal_shadow) {
          *texture->textdata++ = VDP1COLOR(1, 0, priority, 1, 0);
        }
        else {
          int colorindex = ((dot & 0x0F) | colorBank);
          if ((colorindex & 0x8000) && (fixVdp2Regs->SPCTL & 0x20)) {
            *texture->textdata++ = VDP1COLOR(0, colorcl, priority, 0, VDP1COLOR16TO24(colorindex));
          }
          else {
            *texture->textdata++ = VDP1COLOR(1, colorcl, priority, 0, colorindex);
          }
        }
        j += 1;
        charAddr += 1;
      }
      texture->textdata += texture->w;
    }
    break;
  }
  case 1:
  {
    // 4 bpp LUT mode
    u16 temp;
    u32 colorLut = cmd->CMDCOLR * 8;
    u16 i;
    for (i = 0; i < sprite->h; i++)
    {
      u16 j;
      j = 0;
      endcnt = 0;
      while (j < sprite->w)
      {
        dot = T1ReadByte(Vdp1RamRender, charAddr & 0x7FFFF);

        if (!END && endcnt >= 2) {
          *texture->textdata++ = 0;
        }
        else if (((dot >> 4) == 0) && !SPD)
        {
          *texture->textdata++ = 0;
        }
        else if (((dot >> 4) == 0x0F) && !END) // 6. Commandtable end code
        {
          *texture->textdata++ = 0;
          endcnt++;
        }
        else {
          const int colorindex = T1ReadWord(Vdp1RamRender, ((dot >> 4) * 2 + colorLut) & 0x7FFFF);
          if ((colorindex & 0x8000) && MSB_SHADOW) {
            *texture->textdata++ = VDP1COLOR(1, 0, priority, 1, 0);
          }
          else if (colorindex != 0x0000) {
            if ((colorindex & 0x8000) && (fixVdp2Regs->SPCTL & 0x20)) {
              *texture->textdata++ = VDP1COLOR(0, colorcl, 0, 0, VDP1COLOR16TO24(colorindex));
            }
            else {
              temp = colorindex;
              Vdp1ProcessSpritePixel(fixVdp2Regs->SPCTL & 0xF, &temp, &shadow, &normalshadow, &priority, &colorcl);
              if (shadow || normalshadow) {
                *texture->textdata++ = VDP1COLOR(1, 0, priority, 1, 0);
              }
              else {
                *texture->textdata++ = VDP1COLOR(1, colorcl, priority, 0, temp);
              }
            }
          }
          else {
            *texture->textdata++ = VDP1COLOR(1, colorcl, priority, 0, 0);
          }
        }

        j += 1;

        if (!END && endcnt >= 2)
        {
          *texture->textdata++ = 0x00;
        }
        else if (((dot & 0xF) == 0) && !SPD)
        {
          *texture->textdata++ = 0x00;
        }
        else if (((dot & 0x0F) == 0x0F) && !END)
        {
          *texture->textdata++ = 0x0;
          endcnt++;
        }
        else {
          const int colorindex = T1ReadWord(Vdp1RamRender, ((dot & 0xF) * 2 + colorLut) & 0x7FFFF);
          if ((colorindex & 0x8000) && MSB_SHADOW)
          {
            *texture->textdata++ = VDP1COLOR(1, 0, priority, 1, 0);
          }
          else if (colorindex != 0x0000)
          {
            if ((colorindex & 0x8000) && (fixVdp2Regs->SPCTL & 0x20)) {
              *texture->textdata++ = VDP1COLOR(0, colorcl, 0, 0, VDP1COLOR16TO24(colorindex));
            }
            else {
              temp = colorindex;
              Vdp1ProcessSpritePixel(fixVdp2Regs->SPCTL & 0xF, &temp, &shadow, &normalshadow, &priority, &colorcl);
              if (shadow || normalshadow) {
                *texture->textdata++ = VDP1COLOR(1, 0, priority, 1, 0);
              }
              else {
                *texture->textdata++ = VDP1COLOR(1, colorcl, priority, 0, temp);
              }
            }
          }
          else {
            *texture->textdata++ = VDP1COLOR(1, colorcl, priority, 0, 0);
          }
        }
        j += 1;
        charAddr += 1;
      }
      texture->textdata += texture->w;
    }
    break;
  }
  case 2:
  {
    // 8 bpp(64 color) Bank mode
    u32 colorBank = cmd->CMDCOLR & 0xFFC0;
    u16 i, j;
    for (i = 0; i < sprite->h; i++)
    {
      endcnt = 0;
      for (j = 0; j < sprite->w; j++)
      {
        dot = T1ReadByte(Vdp1RamRender, charAddr & 0x7FFFF);
        charAddr++;
        if (endcnt >= 2) {
          *texture->textdata++ = 0x0;
        }
        else if ((dot == 0) && !SPD) *texture->textdata++ = 0x00;
        else if ((dot == 0xFF) && !END) {
          *texture->textdata++ = 0x00;
          endcnt++;
        }
        else if (MSB_SHADOW) {
          *texture->textdata++ = VDP1COLOR(1, 0, priority, 1, 0);
        }
        else if (((dot & 0x3F) | colorBank) == nromal_shadow) {
          *texture->textdata++ = VDP1COLOR(1, 0, priority, 1, 0);
        }
        else {
          const int colorindex = ((dot & 0x3F) | colorBank);
          if ((colorindex & 0x8000) && (fixVdp2Regs->SPCTL & 0x20)) {
            *texture->textdata++ = VDP1COLOR(0, colorcl, priority, 0, VDP1COLOR16TO24(colorindex));
          }
          else {
            *texture->textdata++ = VDP1COLOR(1, colorcl, priority, 0, colorindex);
          }
        }
      }
      texture->textdata += texture->w;
    }
    break;
  }
  case 3:
  {
    // 8 bpp(128 color) Bank mode
    u32 colorBank = cmd->CMDCOLR & 0xFF80;
    u16 i, j;
    for (i = 0; i < sprite->h; i++)
    {
      endcnt = 0;
      for (j = 0; j < sprite->w; j++)
      {
        dot = T1ReadByte(Vdp1RamRender, charAddr & 0x7FFFF);
        charAddr++;
        if (endcnt >= 2) {
          *texture->textdata++ = 0x0;
        }
        else if ((dot == 0) && !SPD) *texture->textdata++ = 0x00;
        else if ((dot == 0xFF) && !END) {
          *texture->textdata++ = 0x00;
          endcnt++;
        }
        else if (MSB_SHADOW) {
          *texture->textdata++ = VDP1COLOR(1, 0, priority, 1, 0);
        }
        else if (((dot & 0x7F) | colorBank) == nromal_shadow) {
          *texture->textdata++ = VDP1COLOR(1, 0, priority, 1, 0);
        }
        else {
          const int colorindex = ((dot & 0x7F) | colorBank);
          if ((colorindex & 0x8000) && (fixVdp2Regs->SPCTL & 0x20)) {
            *texture->textdata++ = VDP1COLOR(0, colorcl, priority, 0, VDP1COLOR16TO24(colorindex));
          }
          else {
            *texture->textdata++ = VDP1COLOR(1, colorcl, priority, 0, colorindex);
          }
        }

      }
      texture->textdata += texture->w;
    }
    break;
  }
  case 4:
  {
    // 8 bpp(256 color) Bank mode
    u32 colorBank = cmd->CMDCOLR & 0xFF00;
    u16 i, j;

    for (i = 0; i < sprite->h; i++) {
      endcnt = 0;
      for (j = 0; j < sprite->w; j++) {
        dot = T1ReadByte(Vdp1RamRender, charAddr & 0x7FFFF);
        charAddr++;
        if (endcnt >= 2) {
          *texture->textdata++ = 0x0;
        }
        else if ((dot == 0) && !SPD) {
          *texture->textdata++ = 0x00;
        }
        else if ((dot == 0xFF) && !END) {
          *texture->textdata++ = 0x0;
          endcnt++;
        }
        else if (MSB_SHADOW) {
          *texture->textdata++ = VDP1COLOR(1, 0, priority, 1, 0);
        }
        else if ((dot | colorBank) == nromal_shadow) {
          *texture->textdata++ = VDP1COLOR(1, 0, priority, 1, 0);
        }
        else {
          u16 colorindex = (dot | colorBank);
          if ((colorindex & 0x8000) && (fixVdp2Regs->SPCTL & 0x20)) {
            *texture->textdata++ = VDP1COLOR(0, colorcl, priority, 0, VDP1COLOR16TO24(colorindex));
          }
          else {
            maskSpritePixel(fixVdp2Regs->SPCTL & 0xF, &colorindex, &colorcl); // ToDo
            *texture->textdata++ = VDP1COLOR(1, colorcl, priority, 0, colorindex);
          }
        }
      }
      texture->textdata += texture->w;
    }
    break;
  }
  case 5:
  {
    // 16 bpp Bank mode
    u16 i, j;

    // hard/vdp2/hon/p09_20.htm#no9_21
    u8 *cclist = (u8 *)&fixVdp2Regs->CCRSA;
    cclist[0] &= 0x1F;
    u8 rgb_alpha = 0xF8 - (((cclist[0] & 0x1F) << 3) & 0xF8);
    rgb_alpha |= priority;

    for (i = 0; i < sprite->h; i++)
    {
      endcnt = 0;
      for (j = 0; j < sprite->w; j++)
      {
        dot = T1ReadWord(Vdp1RamRender, charAddr & 0x7FFFF);
        charAddr += 2;

        if (endcnt == 2) {
          *texture->textdata++ = 0x0;
        }
        else if (!(dot & 0x8000) && !SPD) {
          *texture->textdata++ = 0x00;
        }
        else if ((dot == 0x7FFF) && !END) {
          *texture->textdata++ = 0x0;
          endcnt++;
        }
        else if (MSB_SHADOW || (nromal_shadow != 0 && dot == nromal_shadow)) {
          *texture->textdata++ = VDP1COLOR(0, 1, priority, 1, 0);
        }
        else {
          if (dot & 0x8000 && (fixVdp2Regs->SPCTL & 0x20)) {
            *texture->textdata++ = VDP1COLOR(0, colorcl, priority, 0, VDP1COLOR16TO24(dot));
          }
          else {
            // Vdp1MaskSpritePixel(fixVdp2Regs->SPCTL & 0xF, &dot, &colorcl); //ToDo
            *texture->textdata++ = VDP1COLOR(1, colorcl, priority, 0, dot);
          }
        }
      }
      texture->textdata += texture->w;
    }
    break;
  }
  default:
    VDP1LOG("Unimplemented sprite color mode: %X\n", (cmd->CMDPMOD >> 3) & 0x7);
    break;
  }
}

u32 Vdp1Renderer::readPolygonColor(vdp1cmd_struct *cmd)
{
  int shadow = 0;
  int normalshadow = 0;
  int priority = 0;
  int colorcl = 0;

  int endcnt = 0;
  int nromal_shadow = 0;
  u32 talpha = 0x00; // MSB Color calcuration mode
  u32 shadow_alpha = (u8)0xF8 - (u8)0x80;

  // hard/vdp1/hon/p06_35.htm#6_35
  u8 SPD = 1; // ((cmd->CMDPMOD & 0x40) != 0);    // see-through pixel disable(SPD) hard/vdp1/hon/p06_35.htm
  u8 END = ((cmd->CMDPMOD & 0x80) != 0);    // end-code disable(ECD) hard/vdp1/hon/p06_34.htm
  u8 MSB = ((cmd->CMDPMOD & 0x8000) != 0);
  u32 alpha = 0xFF;
  u32 color = 0x00;
  int SPCCCS = (fixVdp2Regs->SPCTL >> 12) & 0x3;

  readPriority(cmd, &priority, &colorcl, &nromal_shadow);

  switch ((cmd->CMDPMOD >> 3) & 0x7)
  {
  case 0:
  {
    // 4 bpp Bank mode
    u32 colorBank = cmd->CMDCOLR;
    if (colorBank == 0 && !SPD) {
      color = 0;
    }
    else if (MSB || colorBank == nromal_shadow) {
      color = VDP1COLOR(1, 0, priority, 1, 0);
    }
    else {
      const int colorindex = (colorBank);
      if ((colorindex & 0x8000) && (fixVdp2Regs->SPCTL & 0x20)) {
        color = VDP1COLOR(0, colorcl, priority, 0, VDP1COLOR16TO24(colorindex));
      }
      else {
        color = VDP1COLOR(1, colorcl, priority, 0, colorindex);
      }
    }
    break;
  }
  case 1:
  {
    // 4 bpp LUT mode
    u16 temp;
    u32 colorLut = cmd->CMDCOLR * 8;

    if (cmd->CMDCOLR == 0) return 0;

    // RBG and pallet mode
    if ((cmd->CMDCOLR & 0x8000) && (Vdp2Regs->SPCTL & 0x20)) {
      return VDP1COLOR(0, colorcl, priority, 0, VDP1COLOR16TO24(cmd->CMDCOLR));
    }

    temp = T1ReadWord(Vdp1RamRender, colorLut & 0x7FFFF);
    if (temp & 0x8000) {
      if (MSB) color = VDP1COLOR(0, 1, priority, 1, 0);
      else color = VDP1COLOR(0, colorcl, priority, 0, VDP1COLOR16TO24(temp));
    }
    else if (temp != 0x0000) {
      u32 colorBank = temp;
      if (colorBank == 0x0000 && !SPD) {
        color = VDP1COLOR(0, 1, priority, 0, 0);
      }
      else if (MSB || shadow) {
        color = VDP1COLOR(1, 0, priority, 1, 0);
      }
      else {
        const int colorindex = (colorBank);
        if ((colorindex & 0x8000) && (fixVdp2Regs->SPCTL & 0x20)) {
          color = VDP1COLOR(0, colorcl, priority, 0, VDP1COLOR16TO24(colorindex));
        }
        else {
          Vdp1ProcessSpritePixel(fixVdp2Regs->SPCTL & 0xF, &temp, &shadow, &normalshadow, &priority, &colorcl);
          color = VDP1COLOR(1, colorcl, priority, 0, colorindex);
        }
      }
    }
    else {
      color = VDP1COLOR(1, colorcl, priority, 0, 0);
    }
    break;
  }
  case 2: {
    // 8 bpp(64 color) Bank mode
    u32 colorBank = cmd->CMDCOLR & 0xFFC0;
    if (colorBank == 0 && !SPD) {
      color = 0;
    }
    else if (MSB || colorBank == nromal_shadow) {
      color = VDP1COLOR(1, 0, priority, 1, 0);
    }
    else {
      const int colorindex = colorBank;
      if ((colorindex & 0x8000) && (fixVdp2Regs->SPCTL & 0x20)) {
        color = VDP1COLOR(0, colorcl, priority, 0, VDP1COLOR16TO24(colorindex));
      }
      else {
        color = VDP1COLOR(1, colorcl, priority, 0, colorindex);
      }
    }
    break;
  }
  case 3: {
    // 8 bpp(128 color) Bank mode
    u32 colorBank = cmd->CMDCOLR & 0xFF80;
    if (colorBank == 0 && !SPD) {
      color = 0; // VDP1COLOR(0, 1, priority, 0, 0);
    }
    else if (MSB || colorBank == nromal_shadow) {
      color = VDP1COLOR(1, 0, priority, 1, 0);
    }
    else {
      const int colorindex = (colorBank);
      if ((colorindex & 0x8000) && (fixVdp2Regs->SPCTL & 0x20)) {
        color = VDP1COLOR(0, colorcl, priority, 0, VDP1COLOR16TO24(colorindex));
      }
      else {
        color = VDP1COLOR(1, colorcl, priority, 0, colorindex);
      }
    }
    break;
  }
  case 4: {
    // 8 bpp(256 color) Bank mode
    u32 colorBank = cmd->CMDCOLR;

    if ((colorBank == 0x0000) && !SPD) {
      color = 0; // VDP1COLOR(0, 1, priority, 0, 0);
    }
    else if (MSB || colorBank == nromal_shadow) {
      color = VDP1COLOR(1, 0, priority, 1, 0);
    }
    else {
      const int colorindex = (colorBank);
      if ((colorindex & 0x8000) && (fixVdp2Regs->SPCTL & 0x20)) {
        color = VDP1COLOR(0, colorcl, priority, 0, VDP1COLOR16TO24(colorindex));
      }
      else {
        color = VDP1COLOR(1, colorcl, priority, 0, colorindex);
      }
    }
    break;
  }
  case 5:
  {
    // 16 bpp Bank mode
    u16 dot = cmd->CMDCOLR;
    if (!(dot & 0x8000) && !SPD) {
      color = 0x00;
    }
    else if (dot == 0x0000) {
      color = 0x00;
    }
    else if ((dot == 0x7FFF) && !END) {
      color = 0x0;
    }
    else if (MSB || dot == nromal_shadow) {
      color = VDP1COLOR(0, 1, priority, 1, 0);
    }
    else {
      if ((dot & 0x8000) && (fixVdp2Regs->SPCTL & 0x20)) {
        color = VDP1COLOR(0, colorcl, priority, 0, VDP1COLOR16TO24(dot));
      }
      else {
        //Vdp1MaskSpritePixel(fixVdp2Regs->SPCTL & 0xF, &dot, &colorcl);
        color = VDP1COLOR(1, colorcl, priority, 0, dot);
      }
    }
  }
  break;
  default:
    VDP1LOG("Unimplemented sprite color mode: %X\n", (cmd->CMDPMOD >> 3) & 0x7);
    color = 0;
    break;
  }
  return color;
}

int Vdp1Renderer::genPolygon(YglSprite * input, CharTexture * output, float * colors, TextureCache * c, int cash_flg) {
  if (g_vdp1area_on < 0) {
    const char *e = getenv("YAB_VDP1AREA");
    g_vdp1area_on = (e != NULL) ? (e[0] == '1') : (YAB_PROBE_DEFAULT_ON != 0);
  }
  if (g_vdp1area_on) {
    g_vdp1area_q += 1.0;
    g_vdp1area_px += (double)input->w * (double)input->h;
  }
  if (input->uclipmode != 0) fieldNeedsStencil = true;
  unsigned int x = 0, y = 0;
  VdpPipeline *program;
  float * vtxa;
  float q[4];
  YglPipelineId prg = PG_VFP1_GOURAUDSAHDING;
  float * pos;

  if (input->blendmode == VDP1_COLOR_CL_GROW_HALF_TRANSPARENT)
  {
    prg = PG_VFP1_GOURAUDSAHDING_HALFTRANS; // Not supported Yet!
    //prg = PG_VFP1_GOURAUDSAHDING;
    if (input->uclipmode == 0x02) {
      prg = PG_VFP1_GOURAUDSAHDING_HALFTRANS_CLIP_INSIDE;
    }
    else if (input->uclipmode == 0x03) {
      prg = PG_VFP1_GOURAUDSAHDING_HALFTRANS_CLIP_OUTSIDE;
    }
  }
  else if (input->blendmode == VDP1_COLOR_CL_HALF_LUMINANCE)
  {
    prg = PG_VFP1_HALF_LUMINANCE; // Not supported Yet!
    //prg = PG_VFP1_GOURAUDSAHDING;
    if (input->uclipmode == 0x02) {
      prg = PG_VFP1_HALF_LUMINANCE_INSIDE;
    }
    else if (input->uclipmode == 0x03) {
      prg = PG_VFP1_HALF_LUMINANCE_OUTSIDE;
    }
  }
  else if (input->blendmode == VDP1_COLOR_CL_MESH)
  {
    prg = PG_VFP1_MESH;
    if (input->uclipmode == 0x02) {
      prg = PG_VFP1_MESH_CLIP_INSIDE;
    }
    else if (input->uclipmode == 0x03) {
      prg = PG_VFP1_MESH_CLIP_OUTSIDE;
    }
  }
  else if (input->blendmode == VDP1_COLOR_CL_SHADOW) {
    prg = PG_VFP1_SHADOW;
    if (input->uclipmode == 0x02) {
      prg = PG_VFP1_SHADOW_CLIP_INSIDE;
    }
    else if (input->uclipmode == 0x03) {
      prg = PG_VFP1_SHADOW_CLIP_OUTSIDE;
    }
  }
  else if (input->blendmode == VDP1_COLOR_SPD) {
    prg = PG_VFP1_GOURAUDSAHDING_SPD;
    if (input->uclipmode == 0x02) {
      prg = PG_VFP1_GOURAUDSAHDING_SPD_CLIP_INSIDE;
    }
    else if (input->uclipmode == 0x03) {
      prg = PG_VFP1_GOURAUDSAHDING_SPD_CLIP_OUTSIDE;
    }
  }
  else if (input->blendmode == VDP1_SYSTEM_CLIP) {
    prg = PG_VDP1_SYSTEM_CLIP;
  }
  else if (input->blendmode == VDP1_USER_CLIP) {
    prg = PG_VDP1_USER_CLIP;
  }
  else {
    prg = PG_VFP1_GOURAUDSAHDING;
    if (input->uclipmode == 0x02) {
      prg = PG_VFP1_GOURAUDSAHDING_CLIP_INSIDE;
    }
    else if (input->uclipmode == 0x03) {
      prg = PG_VFP1_GOURAUDSAHDING_CLIP_OUTSIDE;
    }
  }


  if (currentPipeLine == nullptr || currentPipeLine->prgid != prg) {
    if (currentPipeLine != nullptr) {
      piplelines.push_back(currentPipeLine);
    }
    program = pipleLineFactory->getPipeline(prg, vulkan, tm, vm);
    currentPipeLine = program;
  }
  else {
    program = currentPipeLine;
  }


  Vertex tmp[4];
  tmp[0].pos[0] = input->vertices[0];
  tmp[0].pos[1] = input->vertices[1];
  tmp[0].pos[2] = 0;
  tmp[0].pos[3] = 1.0;

  tmp[1].pos[0] = input->vertices[2];
  tmp[1].pos[1] = input->vertices[3];
  tmp[1].pos[2] = 0;
  tmp[1].pos[3] = 1.0;

  tmp[2].pos[0] = input->vertices[4];
  tmp[2].pos[1] = input->vertices[5];
  tmp[2].pos[2] = 0;
  tmp[2].pos[3] = 1.0;

  tmp[3].pos[0] = input->vertices[6];
  tmp[3].pos[1] = input->vertices[7];
  tmp[3].pos[2] = 0;
  tmp[3].pos[3] = 1.0;

  // Allocate a new texture
  if (output != NULL) {
    tm->allocate(output, input->w, input->h, &x, &y);

    // Use a cached texture
  }
  else if (c != NULL) {
    x = c->x;
    y = c->y;
  }
  // No texture(System clip or User Clip)
  else {
    x = 0;
    y = 0;
  }

  if (input->flip & 0x1) {
    tmp[0].texCoord[0] = tmp[3].texCoord[0] = (float)((x + input->w) - ATLAS_BIAS);
    tmp[1].texCoord[0] = tmp[2].texCoord[0] = (float)((x)+ATLAS_BIAS);
  }
  else {
    tmp[0].texCoord[0] = tmp[3].texCoord[0] = (float)((x)+ATLAS_BIAS);
    tmp[1].texCoord[0] = tmp[2].texCoord[0] = (float)((x + input->w) - ATLAS_BIAS);
  }
  if (input->flip & 0x2) {
    tmp[0].texCoord[1] = tmp[1].texCoord[1] = (float)((y + input->h) - ATLAS_BIAS);
    tmp[2].texCoord[1] = tmp[3].texCoord[1] = (float)((y)+ATLAS_BIAS);
  }
  else {
    tmp[0].texCoord[1] = tmp[1].texCoord[1] = (float)((y)+ATLAS_BIAS);
    tmp[2].texCoord[1] = tmp[3].texCoord[1] = (float)((y + input->h) - ATLAS_BIAS);
  }

  if (c != NULL && cash_flg == 1)
  {
    c->x = x;
    c->y = y;
  }

  if (colors != nullptr) {
    tmp[0].color[0] = colors[0];
    tmp[0].color[1] = colors[1];
    tmp[0].color[2] = colors[2];
    tmp[0].color[3] = colors[3];

    tmp[1].color[0] = colors[4];
    tmp[1].color[1] = colors[5];
    tmp[1].color[2] = colors[6];
    tmp[1].color[3] = colors[7];

    tmp[2].color[0] = colors[8];
    tmp[2].color[1] = colors[9];
    tmp[2].color[2] = colors[10];
    tmp[2].color[3] = colors[11];

    tmp[3].color[0] = colors[12];
    tmp[3].color[1] = colors[13];
    tmp[3].color[2] = colors[14];
    tmp[3].color[3] = colors[15];
  }

  /* TEMPORARY probe (YAB_VDP1PROBE=1): quads and the screen area they cover, to
     tell a geometry problem from a per-pixel one. */
  {
    static int pp_ = -1; static double pq_, pa_, pn_;
    if (pp_ < 0) { const char *e_ = getenv("YAB_VDP1PROBE"); pp_ = (e_ != NULL && e_[0] == '1'); }
    if (pp_) {
      const float *v_ = input->vertices;
      float x0_ = v_[0], x1_ = v_[0], y0_ = v_[1], y1_ = v_[1];
      for (int k_ = 2; k_ < 8; k_ += 2) {
        if (v_[k_] < x0_) x0_ = v_[k_]; if (v_[k_] > x1_) x1_ = v_[k_];
        if (v_[k_ + 1] < y0_) y0_ = v_[k_ + 1]; if (v_[k_ + 1] > y1_) y1_ = v_[k_ + 1];
      }
      pq_ += 1.0; pa_ += (double)(x1_ - x0_) * (double)(y1_ - y0_); pn_ += 1.0;
      if (((int)pn_ % 60) == 0) {
        fprintf(stderr, "vdp1area: fields=%.0f quads=%.1f area=%.2f screens\n",
                pn_, pq_ / pn_, pa_ / pn_ / ((double)offscreenPass.width * (double)offscreenPass.height));
        pq_ = pa_ = pn_ = 0.0;
      }
    }
  }

  // TESS?
  if (proygonMode == GPU_TESSERATION && prg != PG_VDP1_SYSTEM_CLIP && prg != PG_VDP1_USER_CLIP ) {

    tmp[0].texCoord[2] = 0.0f;
    tmp[0].texCoord[3] = 1.0f;
    tmp[1].texCoord[2] = 0.0f;
    tmp[1].texCoord[3] = 1.0f;
    tmp[2].texCoord[2] = 0.0f;
    tmp[2].texCoord[3] = 1.0f;
    tmp[3].texCoord[2] = 0.0f;
    tmp[3].texCoord[3] = 1.0f;

    /* One four-point patch. */
    program->addVertices(tmp, 4);

  }else{

    /* Subdivided quad: draw the subdivision grid the GLES renderer uses (see
       Vdp1TessGridSize() in vdp1_tess.h) instead of two triangles.  Degenerate quads lose
       one texture half on the plain split; distorted ones follow the diagonal
       where VDP1 interpolates bilinearly.  Texture coordinates stay in atlas
       texel units here (the vertex shader divides by u_texsize) and q is 1,
       exactly like YglTriangleGrowShading_in. */
    {
      int qtess = 1;
      /* The clip rectangles are not VDP1 sprites and are never subdivided
         (the clip path of the GLES backend does not go through its grid). */
      if (prg != PG_VDP1_SYSTEM_CLIP && prg != PG_VDP1_USER_CLIP)
        qtess = Vdp1TessGridSize(input, colors != NULL, proygonMode);
      {
        FILE *f = qdump_file();
        if (f != NULL) {
          const float *v = input->vertices;
          fprintf(f, "Q %d %d %d %d %d %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f\n",
                  qtess, input->dst, colors != NULL, input->w, input->h,
                  v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
        }
      }
      if (qtess > 1) {
        const float * v = input->vertices;
        const int T = qtess;
        const float s_step = (tmp[2].texCoord[0] - tmp[0].texCoord[0]) / (float)T;
        const float t_step = (tmp[2].texCoord[1] - tmp[0].texCoord[1]) / (float)T;
        const float adx = (v[6] - v[0]) / (float)T, ady = (v[7] - v[1]) / (float)T;
        const float bcx = (v[4] - v[2]) / (float)T, bcy = (v[5] - v[3]) / (float)T;

        for (int tv = 0; tv < T; tv++) {
          const float ax = v[0] + adx * tv, ay = v[1] + ady * tv;
          const float bx = v[2] + bcx * tv, by = v[3] + bcy * tv;
          const float abx = (bx - ax) / (float)T, aby = (by - ay) / (float)T;
          const float cx = v[2] + bcx * (tv + 1), cy = v[3] + bcy * (tv + 1);
          const float dx = v[0] + adx * (tv + 1), dy = v[1] + ady * (tv + 1);
          const float dcx = (cx - dx) / (float)T, dcy = (cy - dy) / (float)T;

          for (int tu = 0; tu < T; tu++) {
            const float dax = ax + abx * tu, day = ay + aby * tu;
            const float dbx = dax + abx,     dby = day + aby;
            const float ddx = dx + dcx * tu, ddy = dy + dcy * tu;
            const float dcx2 = ddx + dcx,    dcy2 = ddy + dcy;
            /* Cell corners: lower left, lower right, upper right, upper left
               (same winding as ygles.c).  The quad draw splits them into the two
               triangles it used to be expanded into here. */
            const float cpx[4] = { dax, dbx, dcx2, ddx };
            const float cpy[4] = { day, dby, dcy2, ddy };
            const int   cpu2[4] = { 0, 1, 1, 0 };
            const int   cpv2[4] = { 0, 0, 1, 1 };
            const float s0 = tmp[0].texCoord[0] + s_step * tu;
            const float t0 = tmp[0].texCoord[1] + t_step * tv;
            Vertex quad[4];
            for (int k = 0; k < 4; k++) {
              quad[k].pos[0] = cpx[k];  quad[k].pos[1] = cpy[k];
              quad[k].pos[2] = 0.0f;    quad[k].pos[3] = 1.0f;
              quad[k].texCoord[0] = s0 + s_step * cpu2[k];
              quad[k].texCoord[1] = t0 + t_step * cpv2[k];
              quad[k].texCoord[2] = 0.0f;
              quad[k].texCoord[3] = 1.0f;
              if (colors != NULL) {
                const float uu = (float)(tu + cpu2[k]), vv = (float)(tv + cpv2[k]);
                for (int ch = 0; ch < 4; ch++) {
                  /* bilinear vertex colour, same weights as ygles.c */
                  quad[k].color[ch] = (((tmp[0].color[ch] * (T - uu) + tmp[1].color[ch] * uu) / (float)T * (T - vv))
                                     + ((tmp[3].color[ch] * (T - uu) + tmp[2].color[ch] * uu) / (float)T * vv)) / (float)T;
                }
              }
            }
            program->addQuad(quad);
          }
        }
        return 0;
      }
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


    program->addQuad(tmp);
  }

  return 0;

}

extern "C" {
  extern u8 * Vdp1FrameBuffer[2];
}

void Vdp1Renderer::waitUploads() {
  if (tm != nullptr) tm->waitUploads();
}

void Vdp1Renderer::readFrameBuffer(u32 type, u32 addr, void * out) {

  u32 x = 0;
  u32 y = 0;
  int tvmode = (Vdp1Regs->TVMR & 0x7);
  switch (tvmode) {
  case 0: // 16bit 512x256
  case 2: // 16bit 512x256
  case 4: // 16bit 512x256
    y = (addr >> 10) & 0x1FF;
    x = (addr & 0x3FF) >> 1;
    break;
  case 1: // 8bit 1024x256
    y = (addr >> 10) & 0x3FF;
    x = addr & 0x3FF;
    break;
  case 3: // 8bit 512x512
    y = (addr >> 9) & 0x1FF;
    x = addr & 0x1FF;
    break;
  defalut:
    y = 0;
    x = 0;
    break;
  }


  const int Line = y;
  const int Pix = x;
  if (cpuFramebufferWriteCount[drawframe] || (Pix >= Vdp1Regs->systemclipX2 || Line >= Vdp1Regs->systemclipY2)) {
    switch (type)
    {
    case 0:
      *(u8*)out = T1ReadByte(Vdp1FrameBuffer[drawframe], addr);
      break;
    case 1:
      *(u16*)out = T1ReadWord(Vdp1FrameBuffer[drawframe], addr);
      break;
    case 2:
      *(u32*)out = T1ReadLong(Vdp1FrameBuffer[drawframe], addr);
      break;
    default:
      break;
    }
    return;
  }

  VkDevice device = vulkan->getDevice();
  /* The readback is cached for the field.  If the system clip grew after it was
     taken, the cached area can be smaller than the pixel being read; drop the
     cache so the block below takes it again at the current size instead of
     indexing past the mapped image. */
  if (offscreenPass.color[drawframe].readed &&
      ((int)Pix >= dstWidth || (int)Line >= dstHeight)) {
    offscreenPass.color[drawframe].readed = false;
  }
  if (offscreenPass.color[drawframe].readed == false) {

    VkImage srcImage = offscreenPass.color[drawframe].image;

#if 0 // ToDo: Check if Sanpdragon support direct blit
    // Check if the device supports blitting to linear images
    VkFormatProperties formatProps;
    vkGetPhysicalDeviceFormatProperties(vulkan->getPhysicalDevice(), VK_FORMAT_R8G8B8A8_UNORM, &formatProps);
    if (!(formatProps.linearTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
      std::cerr << "Device does not support blitting to linear tiled images, using copy instead of blit!" << std::endl;
    }
    if (!(formatProps.linearTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) {
      std::cerr << "Device does not support blitting to linear tiled images, using copy instead of blit!" << std::endl;
    }
    if (!(formatProps.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
      std::cerr << "Device does not support blitting to linear tiled images, using copy instead of blit!" << std::endl;
    }
    if (!(formatProps.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) {
      std::cerr << "Device does not support blitting to linear tiled images, using copy instead of blit!" << std::endl;
    }
#endif

    if (dstImage == VK_NULL_HANDLE || dstWidth < Vdp1Regs->systemclipX2 + 1 || dstHeight < Vdp1Regs->systemclipY2 + 1) {

      if (dstImage != VK_NULL_HANDLE) {
        vkDestroyImage(device, dstImage, nullptr);
      }
      if (dstImageMemory != VK_NULL_HANDLE) {
        vkFreeMemory(device, dstImageMemory, nullptr);
      }

      if (dstDeviceImage != VK_NULL_HANDLE) {
        vkDestroyImage(device, dstDeviceImage, nullptr);
      }
      if (dstDeviceImageMemory != VK_NULL_HANDLE) {
        vkFreeMemory(device, dstDeviceImageMemory, nullptr);
      }

      dstWidth = Vdp1Regs->systemclipX2 + 1;
      dstHeight = Vdp1Regs->systemclipY2 + 1;

      {
        // Create the linear tiled destination image to copy to and to read the memory from
        VkImageCreateInfo imageCreateCI(vks::initializers::imageCreateInfo());
        imageCreateCI.imageType = VK_IMAGE_TYPE_2D;
        // Note that vkCmdBlitImage (if supported) will also do format conversions if the swapchain color format would differ
        imageCreateCI.format = VK_FORMAT_R8G8B8A8_UNORM;
        imageCreateCI.extent.width = dstWidth;
        imageCreateCI.extent.height = dstHeight;
        imageCreateCI.extent.depth = 1;
        imageCreateCI.arrayLayers = 1;
        imageCreateCI.mipLevels = 1;
        imageCreateCI.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        imageCreateCI.samples = VK_SAMPLE_COUNT_1_BIT;
        imageCreateCI.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageCreateCI.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

        // Create the image
        VK_CHECK_RESULT(vkCreateImage(device, &imageCreateCI, nullptr, &dstDeviceImage));
        // Create memory to back up the image
        VkMemoryRequirements memRequirements;
        VkMemoryAllocateInfo memAllocInfo(vks::initializers::memoryAllocateInfo());
        vkGetImageMemoryRequirements(vulkan->getDevice(), dstDeviceImage, &memRequirements);
        memAllocInfo.allocationSize = memRequirements.size;
        // Memory must be host visible to copy from
        memAllocInfo.memoryTypeIndex = vulkan->findMemoryType(memRequirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VK_CHECK_RESULT(vkAllocateMemory(device, &memAllocInfo, nullptr, &dstDeviceImageMemory));
        VK_CHECK_RESULT(vkBindImageMemory(device, dstDeviceImage, dstDeviceImageMemory, 0));
      }


      // Create the linear tiled destination image to copy to and to read the memory from
      VkImageCreateInfo imageCreateCI(vks::initializers::imageCreateInfo());
      imageCreateCI.imageType = VK_IMAGE_TYPE_2D;
      // Note that vkCmdBlitImage (if supported) will also do format conversions if the swapchain color format would differ
      imageCreateCI.format = VK_FORMAT_R8G8B8A8_UNORM;
      imageCreateCI.extent.width = dstWidth;
      imageCreateCI.extent.height = dstHeight;
      imageCreateCI.extent.depth = 1;
      imageCreateCI.arrayLayers = 1;
      imageCreateCI.mipLevels = 1;
      imageCreateCI.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      imageCreateCI.samples = VK_SAMPLE_COUNT_1_BIT;
      imageCreateCI.tiling = VK_IMAGE_TILING_LINEAR;
      imageCreateCI.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;

      // Create the image
      VK_CHECK_RESULT(vkCreateImage(device, &imageCreateCI, nullptr, &dstImage));
      // Create memory to back up the image
      VkMemoryRequirements memRequirements;
      VkMemoryAllocateInfo memAllocInfo(vks::initializers::memoryAllocateInfo());
      vkGetImageMemoryRequirements(vulkan->getDevice(), dstImage, &memRequirements);
      memAllocInfo.allocationSize = memRequirements.size;
      // Memory must be host visible to copy from
      memAllocInfo.memoryTypeIndex = vulkan->findMemoryType(memRequirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
      VK_CHECK_RESULT(vkAllocateMemory(device, &memAllocInfo, nullptr, &dstImageMemory));
      VK_CHECK_RESULT(vkBindImageMemory(device, dstImage, dstImageMemory, 0));

    }

    vkUnmapMemory(device, dstImageMemory);

    VkCommandBufferAllocateInfo cmdBufAllocateInfo = vks::initializers::commandBufferAllocateInfo(_command_pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1);
    VkCommandBuffer cmdBuffer;
    VK_CHECK_RESULT(vkAllocateCommandBuffers(device, &cmdBufAllocateInfo, &cmdBuffer));
    // If requested, also start recording for the new command buffer
    VkCommandBufferBeginInfo cmdBufInfo = vks::initializers::commandBufferBeginInfo();
    VK_CHECK_RESULT(vkBeginCommandBuffer(cmdBuffer, &cmdBufInfo));


    // Transition destination image to transfer destination layout
    vks::tools::insertImageMemoryBarrier(
      cmdBuffer,
      dstDeviceImage,
      0,
      VK_ACCESS_TRANSFER_WRITE_BIT,
      VK_IMAGE_LAYOUT_UNDEFINED,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

    /* The colour attachment rests in SHADER_READ_ONLY_OPTIMAL (that is the
       offscreen pass's finalLayout).  Take it for a transfer read and give it
       back further down: the next render pass declares that same layout as its
       initialLayout. */
    vks::tools::insertImageMemoryBarrier(
      cmdBuffer,
      srcImage,
      VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
      VK_ACCESS_TRANSFER_READ_BIT,
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

    // Define the region to blit (we will blit the whole swapchain image)
    VkImageBlit imageBlitRegion{};
    imageBlitRegion.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    imageBlitRegion.srcSubresource.layerCount = 1;
    imageBlitRegion.srcOffsets[1].x = offscreenPass.width;
    imageBlitRegion.srcOffsets[1].y = offscreenPass.height;
    imageBlitRegion.srcOffsets[1].z = 1;
    imageBlitRegion.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    imageBlitRegion.dstSubresource.layerCount = 1;
    imageBlitRegion.dstOffsets[1].x = dstWidth;
    imageBlitRegion.dstOffsets[1].y = dstHeight;
    imageBlitRegion.dstOffsets[1].z = 1;

    // Issue the blit command
    vkCmdBlitImage(
      cmdBuffer,
      srcImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      dstDeviceImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      1,
      &imageBlitRegion,
      VK_FILTER_NEAREST);

    // Transition destination image to transfer destination layout
    vks::tools::insertImageMemoryBarrier(
      cmdBuffer,
      dstImage,
      0,
      VK_ACCESS_TRANSFER_WRITE_BIT,
      VK_IMAGE_LAYOUT_UNDEFINED,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

    // The blit left dstDeviceImage in TRANSFER_DST_OPTIMAL; the copy below reads it.
    vks::tools::insertImageMemoryBarrier(
      cmdBuffer,
      dstDeviceImage,
      VK_ACCESS_TRANSFER_WRITE_BIT,
      VK_ACCESS_TRANSFER_READ_BIT,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

    // Otherwise use image copy (requires us to manually flip components)
    VkImageCopy imageCopyRegion{};
    imageCopyRegion.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    imageCopyRegion.srcSubresource.layerCount = 1;
    imageCopyRegion.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    imageCopyRegion.dstSubresource.layerCount = 1;
    imageCopyRegion.extent.width = dstWidth;
    imageCopyRegion.extent.height = dstHeight;
    imageCopyRegion.extent.depth = 1;

    // Issue the copy command
    vkCmdCopyImage(
      cmdBuffer,
      dstDeviceImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      1,
      &imageCopyRegion);

    // Give the colour attachment back in the layout the offscreen pass begins in.
    vks::tools::insertImageMemoryBarrier(
      cmdBuffer,
      srcImage,
      VK_ACCESS_TRANSFER_READ_BIT,
      VK_ACCESS_SHADER_READ_BIT,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
      VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

    VK_CHECK_RESULT(vkEndCommandBuffer(cmdBuffer));

    VkSubmitInfo submitInfo = vks::initializers::submitInfo();
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &cmdBuffer;
    // Create fence to ensure that the command buffer has finished executing
    VkFenceCreateInfo fenceInfo = vks::initializers::fenceCreateInfo(VK_FLAGS_NONE);
    VkFence fence;
    VK_CHECK_RESULT(vkCreateFence(device, &fenceInfo, nullptr, &fence));
    // Submit to the queue
    VK_CHECK_RESULT(yabLibretroVkQueueSubmit(vulkan->getVulkanQueue(), 1, &submitInfo, fence));
    // Wait for the fence to signal that command buffer has finished executing
    VK_CHECK_RESULT(vkWaitForFences(device, 1, &fence, VK_TRUE, DEFAULT_FENCE_TIMEOUT));
    vkDestroyFence(device, fence, nullptr);
    vkFreeCommandBuffers(device, _command_pool, 1, &cmdBuffer);

    // Get layout of the image (including row pitch)
    VkImageSubresource subResource{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 };
    VkSubresourceLayout subResourceLayout;
    vkGetImageSubresourceLayout(device, dstImage, &subResource, &subResourceLayout);

    // Map image memory so we can start copying from it
    const char* data;
    vkMapMemory(device, dstImageMemory, 0, VK_WHOLE_SIZE, 0, (void**)&data);
    data += subResourceLayout.offset;
    this->frameBuffer = (void*)data;
    offscreenPass.color[drawframe].readed = true;
  }

  int index;
  if ((dstWidth) >= 640) {
    index = ((dstHeight - 1) - Line) *((dstWidth) * 4) + ((Pix << 1)) * 4;
  }
  else {
    index = ((dstHeight - 1) - Line) * (dstWidth * 4) + Pix * 4;
  }

  // 16bit mode
  if ((Vdp2Regs->SPCTL & 0xF) < 8) {
    // ToDo: index color mode
    switch (type) {
    case 1: {
      u8 r = *((u8*)(frameBuffer)+index);
      u16 g = *((u8*)(frameBuffer)+index + 1);
      u8 b = *((u8*)(frameBuffer)+index + 2);
      u16 a = *((u8*)(frameBuffer)+index + 3);
      if ((a & 0x40) == 0) {
        *(u16*)out = ((r >> 3) & 0x1f) | (((g >> 3) & 0x1f) << 5) | (((b >> 3) & 0x1F) << 10);
        if ((*(u16*)out) != 0) *(u16*)out |= 0x8000;
      }
      else {
        u8 sptype = Vdp2Regs->SPCTL & 0x0F;
        switch (sptype) {
        case 0:
          *(u16*)out = ((a << (5 + 8)) & 0xE000) | (((a >> 3) & 0x03) << 11) | (((g << 8) | r) & 0x7FF);
          break;
        case 1:
          *(u16*)out = ((a << (5 + 8)) & 0xE000) | (((a >> 3) & 0x03) << 11) | (((g << 8) | r) & 0x7FF);
          break;
        default:
          *(u16*)out = 0;
          LOG("VIDOGLVdp1ReadFrameBuffer sprite type %d is not supported", sptype);
          break;
        }
      }
    }
            break;
    case 2: {
      u32 r = *((u8*)(frameBuffer)+index);
      u32 g = *((u8*)(frameBuffer)+index + 1);
      u32 b = *((u8*)(frameBuffer)+index + 2);
      u32 r2 = *((u8*)(frameBuffer)+index + 4);
      u32 g2 = *((u8*)(frameBuffer)+index + 5);
      u32 b2 = *((u8*)(frameBuffer)+index + 6);
      /*  BBBBBGGGGGRRRRR */
      *(u32*)out = (((r2 >> 3) & 0x1f) | (((g2 >> 3) & 0x1f) << 5) | (((b2 >> 3) & 0x1F) << 10) | 0x8000) |
        ((((r >> 3) & 0x1f) | (((g >> 3) & 0x1f) << 5) | (((b >> 3) & 0x1F) << 10) | 0x8000) << 16);
    }
            break;
    }
  }
  // 8bitmode
  else {
    u16 r = *((u8*)(frameBuffer)+index);
    u16 r2 = *((u8*)(frameBuffer)+index + 4);
    *(u16*)out = (r << 8) | (r2 << 0);
  }


}

void Vdp1Renderer::blitCpuWrittenFramebuffer(int target) {
  VkDevice device = vulkan->getDevice();
  if (cpuFramebufferWriteCount[target] == 0) return;

  cpuFramebufferWriteCount[target] = 0;
  cpuBlitTarget = target;
  //cpuFramebufferWriteCount[1] = 0;


  VkImage dstImage = offscreenPass.color[target].image;
  if (writeImage == VK_NULL_HANDLE || writeWidth < Vdp1Regs->systemclipX2 + 1 || writeHeight < Vdp1Regs->systemclipY2 + 1) {


    if (writeImage != VK_NULL_HANDLE) {
      vkDestroyImage(device, writeImage, nullptr);
    }
    if (writeImageMemory != VK_NULL_HANDLE) {
      vkFreeMemory(device, writeImageMemory, nullptr);
    }
#if 0
    if (dstDeviceImage != VK_NULL_HANDLE) {
      vkDestroyImage(device, dstDeviceImage, nullptr);
    }
    if (dstDeviceImageMemory != VK_NULL_HANDLE) {
      vkFreeMemory(device, dstDeviceImageMemory, nullptr);
    }
#endif

    writeWidth = Vdp1Regs->systemclipX2 + 1;
    writeHeight = Vdp1Regs->systemclipY2 + 1;

#if 0
    {
      // Create the linear tiled destination image to copy to and to read the memory from
      VkImageCreateInfo imageCreateCI(vks::initializers::imageCreateInfo());
      imageCreateCI.imageType = VK_IMAGE_TYPE_2D;
      // Note that vkCmdBlitImage (if supported) will also do format conversions if the swapchain color format would differ
      imageCreateCI.format = VK_FORMAT_R8G8B8A8_UNORM;
      imageCreateCI.extent.width = writeWidth;
      imageCreateCI.extent.height = writeHeight;
      imageCreateCI.extent.depth = 1;
      imageCreateCI.arrayLayers = 1;
      imageCreateCI.mipLevels = 1;
      imageCreateCI.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      imageCreateCI.samples = VK_SAMPLE_COUNT_1_BIT;
      imageCreateCI.tiling = VK_IMAGE_TILING_OPTIMAL;
      imageCreateCI.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

      // Create the image
      VK_CHECK_RESULT(vkCreateImage(device, &imageCreateCI, nullptr, &writeDeviceImage));
      // Create memory to back up the image
      VkMemoryRequirements memRequirements;
      VkMemoryAllocateInfo memAllocInfo(vks::initializers::memoryAllocateInfo());
      vkGetImageMemoryRequirements(vulkan->getDevice(), writeDeviceImage, &memRequirements);
      memAllocInfo.allocationSize = memRequirements.size;
      // Memory must be host visible to copy from
      memAllocInfo.memoryTypeIndex = vulkan->findMemoryType(memRequirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      VK_CHECK_RESULT(vkAllocateMemory(device, &memAllocInfo, nullptr, &writeDeviceImageMemory));
      VK_CHECK_RESULT(vkBindImageMemory(device, writeDeviceImage, writeDeviceImageMemory, 0));
    }
#endif

    {
      // Create the linear tiled destination image to copy to and to read the memory from
      VkImageCreateInfo imageCreateCI(vks::initializers::imageCreateInfo());
      imageCreateCI.imageType = VK_IMAGE_TYPE_2D;
      // Note that vkCmdBlitImage (if supported) will also do format conversions if the swapchain color format would differ
      imageCreateCI.format = VK_FORMAT_R8G8B8A8_UNORM;
      imageCreateCI.extent.width = writeWidth;
      imageCreateCI.extent.height = writeHeight;
      imageCreateCI.extent.depth = 1;
      imageCreateCI.arrayLayers = 1;
      imageCreateCI.mipLevels = 1;
      imageCreateCI.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      imageCreateCI.samples = VK_SAMPLE_COUNT_1_BIT;
      imageCreateCI.tiling = VK_IMAGE_TILING_LINEAR;
      imageCreateCI.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

      // Create the image
      VK_CHECK_RESULT(vkCreateImage(device, &imageCreateCI, nullptr, &writeImage));
      // Create memory to back up the image
      VkMemoryRequirements memRequirements;
      VkMemoryAllocateInfo memAllocInfo(vks::initializers::memoryAllocateInfo());
      vkGetImageMemoryRequirements(vulkan->getDevice(), writeImage, &memRequirements);
      memAllocInfo.allocationSize = memRequirements.size;
      // Memory must be host visible to copy from
      memAllocInfo.memoryTypeIndex = vulkan->findMemoryType(memRequirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
      VK_CHECK_RESULT(vkAllocateMemory(device, &memAllocInfo, nullptr, &writeImageMemory));
      VK_CHECK_RESULT(vkBindImageMemory(device, writeImage, writeImageMemory, 0));
      writeImageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    }
  }


  // Get layout of the image (including row pitch)
  VkImageSubresource subResource{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 };
  VkSubresourceLayout subResourceLayout;
  vkGetImageSubresourceLayout(device, writeImage, &subResource, &subResourceLayout);

  // Map image memory so we can start copying from it
  uint32_t* data;
  vkMapMemory(device, writeImageMemory, 0, VK_WHOLE_SIZE, 0, (void**)&data);
  data += subResourceLayout.offset / 4;

  /* A linear-tiled image does not necessarily have rowPitch == width * 4: the
     driver pads every row.  Writing with the width as the row stride shifts
     each row sideways by the padding and shears the whole image (the NFS
     loading screen showed exactly that). */
  const uint32_t dstPitch = (uint32_t)(subResourceLayout.rowPitch / 4);
  for (int v = 0; v < writeHeight; v++) {
    for (int u = 0; u < writeWidth; u++) {
      data[dstPitch * (writeHeight - 1 - v) + u] = cpuWriteBuffer[cpuWidth*(cpuHeight - 1 - v) + u];
    }
  }

  vkUnmapMemory(device, writeImageMemory);

  VkCommandBufferAllocateInfo cmdBufAllocateInfo = vks::initializers::commandBufferAllocateInfo(_command_pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1);
  VkCommandBuffer cmdBuffer;
  VK_CHECK_RESULT(vkAllocateCommandBuffers(device, &cmdBufAllocateInfo, &cmdBuffer));
  // If requested, also start recording for the new command buffer
  VkCommandBufferBeginInfo cmdBufInfo = vks::initializers::commandBufferBeginInfo();
  VK_CHECK_RESULT(vkBeginCommandBuffer(cmdBuffer, &cmdBufInfo));

  /* The colour attachment rests in SHADER_READ_ONLY_OPTIMAL (the offscreen
     pass's finalLayout); the blit writes it and the barrier further down puts
     it back, because the next render pass begins in that layout. */
  vks::tools::insertImageMemoryBarrier(
    cmdBuffer,
    dstImage,
    VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
    VK_ACCESS_TRANSFER_WRITE_BIT,
    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
    VK_PIPELINE_STAGE_TRANSFER_BIT,
    VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });


  /* writeImage is host-written; the host write has to be made visible to the
     transfer read, and the layout used here is whatever the previous
     submission left it in. */
  vks::tools::insertImageMemoryBarrier(
    cmdBuffer,
    writeImage,
    VK_ACCESS_HOST_WRITE_BIT,
    VK_ACCESS_TRANSFER_READ_BIT,
    writeImageLayout,
    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
    VK_PIPELINE_STAGE_HOST_BIT,
    VK_PIPELINE_STAGE_TRANSFER_BIT,
    VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

  // Define the region to blit (we will blit the whole swapchain image)
  VkImageBlit imageBlitRegion{};
  imageBlitRegion.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  imageBlitRegion.srcSubresource.layerCount = 1;
  imageBlitRegion.srcOffsets[1].x = writeWidth * ((float)vdp2Width / (float)writeWidth);
  /* The CPU-written rows are copied bottom-up (framebuffer y = 0 is the last
     row of the image), so if the system clip is taller than the VDP2 screen
     the rows outside the screen sit at the low end of the image and the source
     rect has to start there: row 0 is framebuffer y = writeHeight - 1. */
  if ((int32_t)writeHeight > (int32_t)vdp2Height) {
    imageBlitRegion.srcOffsets[0].y = (int32_t)writeHeight - (int32_t)vdp2Height;
    imageBlitRegion.srcOffsets[1].y = (int32_t)writeHeight;
  }
  else {
    imageBlitRegion.srcOffsets[1].y = writeHeight * ((float)vdp2Height / (float)writeHeight);
  }
  imageBlitRegion.srcOffsets[1].z = 1;
  imageBlitRegion.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  imageBlitRegion.dstSubresource.layerCount = 1;
  imageBlitRegion.dstOffsets[1].x = offscreenPass.width;
  imageBlitRegion.dstOffsets[1].y = offscreenPass.height;
  imageBlitRegion.dstOffsets[1].z = 1;

  // Issue the blit command
  vkCmdBlitImage(
    cmdBuffer,
    writeImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
    dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    1,
    &imageBlitRegion,
    VK_FILTER_NEAREST);

  // Give the colour attachment back in the layout the offscreen pass begins in.
  vks::tools::insertImageMemoryBarrier(
    cmdBuffer,
    dstImage,
    VK_ACCESS_TRANSFER_WRITE_BIT,
    VK_ACCESS_SHADER_READ_BIT,
    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    VK_PIPELINE_STAGE_TRANSFER_BIT,
    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
    VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

  VK_CHECK_RESULT(vkEndCommandBuffer(cmdBuffer));

  VkSubmitInfo submitInfo = vks::initializers::submitInfo();
  submitInfo.commandBufferCount = 1;
  submitInfo.pCommandBuffers = &cmdBuffer;
  // Create fence to ensure that the command buffer has finished executing
  VkFenceCreateInfo fenceInfo = vks::initializers::fenceCreateInfo(VK_FLAGS_NONE);
  VkFence fence;
  VK_CHECK_RESULT(vkCreateFence(device, &fenceInfo, nullptr, &fence));
  // Submit to the queue
  VK_CHECK_RESULT(yabLibretroVkQueueSubmit(vulkan->getVulkanQueue(), 1, &submitInfo, fence));
  // Wait for the fence to signal that command buffer has finished executing
  VK_CHECK_RESULT(vkWaitForFences(device, 1, &fence, VK_TRUE, DEFAULT_FENCE_TIMEOUT));
  vkDestroyFence(device, fence, nullptr);
  vkFreeCommandBuffers(device, _command_pool, 1, &cmdBuffer);

  writeImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

}


void Vdp1Renderer::writeFrameBuffer(u32 type, u32 addr, u32 val) {
  switch (type)
  {
  case 0:
    T1WriteByte(Vdp1FrameBuffer[drawframe], addr, val);
    break;
  case 1:
    T1WriteWord(Vdp1FrameBuffer[drawframe], addr, val);
    break;
  case 2:
    T1WriteLong(Vdp1FrameBuffer[drawframe], addr, val);
    break;
  default:
    break;
  }

  int tvmode = (Vdp1Regs->TVMR & 0x7);
  switch (tvmode) {
  case 0: // 16bit 512x256
  case 2: // 16bit 512x256
  case 4: // 16bit 512x256
  {
    if (cpuWidth != 512 || cpuHeight != 256) {
      cpuWidth = 512;
      cpuHeight = 256;
      if (cpuWriteBuffer != nullptr) {
        delete[] cpuWriteBuffer;
      }
      cpuWriteBuffer = new uint32_t[cpuWidth * cpuHeight];
    }


    u32 y = (addr >> 10) & 0xFF;
    u32 x = (addr & 0x3FF) >> 1;
    if (x >= cpuWidth || y >= cpuHeight) {
      return;
    }
    u32 texaddr = cpuWidth * (cpuHeight - y - 1) + x;

    switch (type)
    {
    case 0:
      LOG("VIDOGLVdp1WriteFrameBuffer: Unimplement CPU write framebuffer %d\n", type);
      break;
    case 1:
      if (val & 0x8000) {
        cpuWriteBuffer[texaddr] = VDP1COLOR(0, 0, 0, 0, VDP1COLOR16TO24(val));
      }
      else {
        spritepixelinfo_struct spi = { 0 };
        u16 val16 = val;
        Vdp1GetSpritePixelInfo(Vdp2Regs->SPCTL & 0x0F, &val16, &spi);
        cpuWriteBuffer[texaddr] = VDP1COLOR(1, spi.colorcalc, spi.priority, 0, val);
      }
      break;
    case 2: {
      u16 color = (u16)((val >> 16) & 0xFFFF);
      if (color & 0x8000) {
        cpuWriteBuffer[texaddr] = VDP1COLOR(0, 0, 0, 0, VDP1COLOR16TO24(color));
      }
      else {
        spritepixelinfo_struct spi = { 0 };
        Vdp1GetSpritePixelInfo(Vdp2Regs->SPCTL & 0x0F, &color, &spi);
        cpuWriteBuffer[texaddr] = VDP1COLOR(1, spi.colorcalc, spi.priority, 0, color);
      }
      color = (u16)(val & 0xFFFF);
      if (color & 0x8000) {
        cpuWriteBuffer[texaddr + 1] = VDP1COLOR(0, 0, 0, 0, VDP1COLOR16TO24((color)));
      }
      else {
        spritepixelinfo_struct spi = { 0 };
        Vdp1GetSpritePixelInfo(Vdp2Regs->SPCTL & 0x0F, &color, &spi);
        cpuWriteBuffer[texaddr + 1] = VDP1COLOR(1, spi.colorcalc, spi.priority, 0, color);
      }
      break;
    }
    default:
      break;
    }
    break;
  }
  case 1: { // 8bit 1024x256

    if (cpuWidth != 1024 || cpuHeight != 256) {
      cpuWidth = 1024;
      cpuHeight = 256;
      if (cpuWriteBuffer != nullptr) {
        delete[] cpuWriteBuffer;
      }
      cpuWriteBuffer = new uint32_t[cpuWidth * cpuHeight];
    }


    u32 y = (addr >> 10) & 0xFF;
    u32 x = (addr & 0x3FF) >> 1;
    if (x >= cpuWidth || y >= cpuHeight) {
      return;
    }
    u32 texaddr = cpuWidth * (cpuHeight - y - 1) + x;
    switch (type)
    {
    case 0:
      LOG("VIDOGLVdp1WriteFrameBuffer: Unimplement CPU write framebuffer %d\n", type);
      break;
    case 1:
      cpuWriteBuffer[texaddr] = VDP1COLOR(1, 0, 0, 0, (val >> 8) & 0xFF);
      cpuWriteBuffer[texaddr + 1] = VDP1COLOR(1, 0, 0, 0, val & 0xFF);
      break;
    case 2:
      LOG("VIDOGLVdp1WriteFrameBuffer: Unimplement CPU write framebuffer %d\n", type);
      break;
    }

    break;
  }
  case 3: { // 8bit 512x512

    if (cpuWidth != 512 || cpuHeight != 512) {
      cpuWidth = 512;
      cpuHeight = 512;
      if (cpuWriteBuffer != nullptr) {
        delete[] cpuWriteBuffer;
      }
      cpuWriteBuffer = new uint32_t[cpuWidth * cpuHeight];
    }


    u32 y = (addr >> 9) & 0x1FF;
    u32 x = addr & 0x1FF;
    if (x >= cpuWidth || y >= cpuHeight) {
      return;
    }
    u32 texaddr = cpuWidth * (cpuHeight - y - 1) + x;
    switch (type)
    {
    case 0:
      LOG("VIDOGLVdp1WriteFrameBuffer: Unimplement CPU write framebuffer %d\n", type);
      break;
    case 1:
      cpuWriteBuffer[texaddr] = VDP1COLOR(1, 0, 0, 0, (val >> 8) & 0xFF);
      cpuWriteBuffer[texaddr + 1] = VDP1COLOR(1, 0, 0, 0, val & 0xFF);
      break;
    case 2:
      LOG("VIDOGLVdp1WriteFrameBuffer: Unimplement CPU write framebuffer %d\n", type);
      break;
    }
    break;
  }
        defalut:
          break;
  }

  if (cpuFramebufferWriteCount[drawframe] == 0) {
    FRAMELOG("VIDOGLVdp1WriteFrameBuffer: CPU write framebuffer %d:1\n", drawframe);
  }
  cpuFramebufferWriteCount[drawframe]++;

}

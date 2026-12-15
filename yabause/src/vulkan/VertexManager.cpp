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

#include "VertexManager.h"
#include "VIDVulkan.h"
#include <iostream>

VertexManager::VertexManager(VIDVulkan * vulkan) {
  this->vulkan = vulkan;
}

VertexManager::~VertexManager() {

  for (size_t s = 0; s < blockSets.size(); s++) {
    for (size_t i = 0; i < blockSets[s].size(); i++) {
      blockSets[s][i].freeBuffers(vulkan->getDevice());
    }
    blockSets[s].clear();
  }
  blockSets.clear();

  if (quadIndexBuffer != VK_NULL_HANDLE) {
    const VkDevice device = vulkan->getDevice();
    vkDeviceWaitIdle(device);
    vkDestroyBuffer(device, quadIndexBuffer, nullptr);
    quadIndexBuffer = VK_NULL_HANDLE;
  }
  if (quadIndexBufferMemory != VK_NULL_HANDLE) {
    vkFreeMemory(vulkan->getDevice(), quadIndexBufferMemory, nullptr);
    quadIndexBufferMemory = VK_NULL_HANDLE;
  }
}

void VertexManager::init(unsigned int vertexSize) {

  VkDevice device = vulkan->getDevice();

  for (size_t s = 0; s < blockSets.size(); s++)
    for (size_t i = 0; i < blockSets[s].size(); i++)
      blockSets[s][i].freeBuffers(device);
  blockSets.clear();

  baseVertexBlockSize = sizeof(Vertex) * vertexSize;

  /* sets = frames in flight + 1.  Window::BeginRender only hands a sync index
     back when the frame that used it is done, and it does that once per field,
     so by the time field N starts, the frame that last read this set (N - sets
     fields ago) has finished.  The count comes from the front end; when it is
     not known yet, four sets (three slots worth of slack) are the safe default. */
  unsigned int slots = (unsigned int)vulkan->getFrameBufferCount();
  if (slots < 3) slots = 3;
  if (slots > 8) slots = 8;
  blockSets.assign(slots + 1, vector<VertexBlock>());
  activeSet = 0;
  LOG_INFO("vulkan: %u vertex buffer sets (%u frame slots)", (unsigned)blockSets.size(), slots);

  VertexBlock block;
  genBlock(block, baseVertexBlockSize);
  blockSets[0].push_back(block);
}

void VertexManager::genBlock(VertexBlock & block, unsigned int vertexSize) {

  std::cout << "genBlock " << " vertexSize=" << vertexSize << std::endl;
  const VkDevice device = vulkan->getDevice();

  VkDeviceSize bufferSize = vertexSize;

  /* Unified memory: the vertex/index buffers are host-visible themselves, so the
     field's geometry is written straight into the buffer the GPU reads.  A
     per-field staging copy plus a transfer->vertex barrier costs about as much
     as the frame's whole upload on the low-clock iGPU (measured: 445 us/field
     of the 580 us upload flush), and on integrated parts the copy buys nothing.
     Discrete GPUs keep the staging path: their host-visible heap is small and
     slow, and a copy there is the cheaper side. */
  block.unified = vulkan->hasUnifiedMemory();

  if (block.unified) {
    vulkan->createBuffer(bufferSize,
      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
      block._vertexBuffer, block._vertexBufferMemory);
  }
  else {
    vulkan->createBuffer(bufferSize,
      VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
      block._vertexBuffer, block._vertexBufferMemory);

    vulkan->createBuffer(bufferSize,
      VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
      block.stagingBuffer, block.stagingBufferMemory);
  }

  block.vbufferSize = bufferSize;

#if 0
  VkCommandPoolCreateInfo pool_create_info{};
  pool_create_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  pool_create_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pool_create_info.queueFamilyIndex = vulkan->getVulkanGraphicsQueueFamilyIndex();
  vkCreateCommandPool(device, &pool_create_info, nullptr, &commandPool);

  VkCommandBufferAllocateInfo allocInfo = {};
  allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;

  allocInfo.commandPool = commandPool;
  allocInfo.commandBufferCount = 1;

  vkAllocateCommandBuffers(device, &allocInfo, &block.commandBuffer);
#endif

  if (block.unified) {
    vkMapMemory(device, block._vertexBufferMemory, 0, block.vbufferSize, 0, (void**)&block.vdata);
  }
  else {
    vkMapMemory(device, block.stagingBufferMemory, 0, block.vbufferSize, 0, (void**)&block.vdata);
  }


}

void VertexManager::copyBuffer(VkCommandBuffer commandBuffer, VkBuffer srcBuffer, VkBuffer dstBuffer, uint32_t offset, VkDeviceSize size) {
  VkBufferCopy copyRegion = {};
  copyRegion.srcOffset = 0; // Optional
  copyRegion.dstOffset = offset; // Optional
  copyRegion.size = size;
  vkCmdCopyBuffer(commandBuffer, srcBuffer, dstBuffer, 1, &copyRegion);
}


void VertexManager::reset() {
  /* Next set: whatever was written last field is still being read by the GPU.
     See init() for the count. */
  if (blockSets.size() > 1)
    activeSet = (activeSet + 1) % (unsigned int)blockSets.size();

  vector<VertexBlock> & vb = blocks();
  if (vb.empty()) {
    VertexBlock nb;
    genBlock(nb, baseVertexBlockSize);
    vb.push_back(nb);
  }
  currentBlock = 0;
  vb[0].currentVertex = 0;
}

void VertexManager::add(
  const Vertex * vertices,
  size_t count,
  uint32_t & block,
  uint32_t & vertexOffset
) {

  VkDevice device = vulkan->getDevice();
  VkDeviceSize bufferSize;
  vector<VertexBlock> & vb = blocks();
  if (vb.empty()) {
    VertexBlock nb;
    genBlock(nb, baseVertexBlockSize);
    vb.push_back(nb);
  }
  const int reqVertexSize =
      (int)vb[(size_t)currentBlock].currentVertex + (int)(sizeof(Vertex) * count);

  if (vb[(size_t)currentBlock].vbufferSize < reqVertexSize) {

    std::cout << "buffer Over (" << currentBlock << ") vertexSize=" << vb[(size_t)currentBlock].vbufferSize
      << "/" << reqVertexSize << std::endl;

    currentBlock++;
    if (currentBlock >= (int)vb.size()) {
      VertexBlock newBlock;
      genBlock(newBlock, baseVertexBlockSize + sizeof(Vertex) * count * 2);
      vb.push_back(newBlock);
    }

    VertexBlock & next = vb[(size_t)currentBlock];
    if (next.vbufferSize < reqVertexSize) {

      std::cout << "Used buffer Over (" << currentBlock << ") vertexSize=" << next.vbufferSize
        << "/" << reqVertexSize << std::endl;

      next.freeBuffers(device);
      genBlock(next, reqVertexSize + baseVertexBlockSize);
    }

    next.currentVertex = 0;
  }

  /* Bound after the growth above: push_back may have moved the set, so a
     reference taken before it would write into freed memory. */
  VertexBlock & dst = vb[(size_t)currentBlock];

  // copy vertex buffer
  bufferSize = sizeof(Vertex) * count;
  memcpy(dst.vdata + dst.currentVertex, vertices, (size_t)bufferSize);
  vertexOffset = dst.currentVertex;
  dst.currentVertex += bufferSize;

  block = currentBlock;
}


void VertexManager::flush(VkCommandBuffer commandBuffer) {

  VkDevice device = vulkan->getDevice();

  vector<VertexBlock> & vb = blocks();

  for (int i = 0; i < currentBlock + 1; i++) {

    if (vb[(size_t)i].currentVertex <= 0) {
      continue;
    }

    /* Unified memory: the CPU already wrote the buffer the draw reads (the
       writes are coherent), so there is nothing to record. */
    if (vb[(size_t)i].unified) {
      continue;
    }

    vkUnmapMemory(device, vb[(size_t)i].stagingBufferMemory);

    copyBuffer(commandBuffer,
      vb[(size_t)i].stagingBuffer,
      vb[(size_t)i]._vertexBuffer,
      0, vb[(size_t)i].currentVertex);

    VkMemoryBarrier memoryBarrier = {};
    memoryBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    memoryBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      memoryBarrier.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;

    vkCmdPipelineBarrier(
      commandBuffer,
      VK_PIPELINE_STAGE_TRANSFER_BIT,      // srcStageMask
      VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,   // dstStageMask
      0,
      1,                                    // memoryBarrierCount
      &memoryBarrier,                       // pMemoryBarriers
      0, nullptr,
      0, nullptr
    );


    vkMapMemory(device, vb[(size_t)i].stagingBufferMemory, 0, vb[(size_t)i].vbufferSize, 0, (void**)&vb[(size_t)i].vdata);

  }

}

/* The shared quad indices.  Four vertices per quad, "0,1,2, 2,3,0" repeated:
   the GLES renderer expands a quad into six vertices and calls glDrawArrays
   (ygles.c: YglPrintVertex with the same six corners), which costs a third more
   vertex fetch and makes the CPU write the two shared corners twice.  Here the
   four corners are written once and every draw indexes the same pattern, so a
   field writes no index data at all.

   The buffer holds the whole addressable range from the start (16384 quads,
   192 KB) and is only destroyed with the manager: a grown buffer would have to
   replace one that a command buffer still being recorded may already have
   bound, and destroying that invalidates the command buffer. */
VkBuffer VertexManager::getQuadIndexBuffer(uint32_t & quads) {

  /* A uint16 index reaches 65535, i.e. 16384 quads of four vertices.  Past that
     the pattern cannot address the geometry; the vertex count this path used to
     write with lastVertex offsets wrapped at the same point, so the picture was
     already broken there -- say so instead of wrapping silently. */
  if (quads > kMaxQuads) {
    static bool warned = false;
    if (!warned) {
      warned = true;
      LOG_WARN("vulkan: a draw asks for %u quads, past the 16-bit index range (%u);"
               " the geometry is clipped", (unsigned)quads, (unsigned)kMaxQuads);
    }
    quads = kMaxQuads;
  }

  if (quadIndexBuffer == VK_NULL_HANDLE) {
    const VkDevice device = vulkan->getDevice();
    const VkDeviceSize size = (VkDeviceSize)kMaxQuads * 6 * sizeof(uint16_t);
    vulkan->createBuffer(size,
      VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
      quadIndexBuffer, quadIndexBufferMemory);

    void * data = nullptr;
    if (vkMapMemory(device, quadIndexBufferMemory, 0, size, 0, &data) == VK_SUCCESS) {
      uint16_t * idx = (uint16_t*)data;
      for (uint32_t q = 0; q < kMaxQuads; q++) {
        const uint16_t base = (uint16_t)(q * 4);
        idx[q * 6 + 0] = (uint16_t)(base + 0);
        idx[q * 6 + 1] = (uint16_t)(base + 1);
        idx[q * 6 + 2] = (uint16_t)(base + 2);
        idx[q * 6 + 3] = (uint16_t)(base + 2);
        idx[q * 6 + 4] = (uint16_t)(base + 3);
        idx[q * 6 + 5] = (uint16_t)(base + 0);
      }
      vkUnmapMemory(device, quadIndexBufferMemory);
    }
    LOG_INFO("vulkan: quad index pattern %u quads (%u bytes)", (unsigned)kMaxQuads, (unsigned)size);
  }
  return quadIndexBuffer;
}

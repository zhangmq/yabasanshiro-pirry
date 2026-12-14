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
}

void VertexManager::init(unsigned int vertexSize, unsigned int indexSize) {

  VkDevice device = vulkan->getDevice();

  for (size_t s = 0; s < blockSets.size(); s++)
    for (size_t i = 0; i < blockSets[s].size(); i++)
      blockSets[s][i].freeBuffers(device);
  blockSets.clear();

  baseVertexBlockSize = sizeof(Vertex) * vertexSize;
  baseIndexBlockSize = sizeof(uint16_t) * indexSize;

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
  genBlock(block, baseVertexBlockSize, baseIndexBlockSize);
  blockSets[0].push_back(block);
}

void VertexManager::genBlock(VertexBlock & block, unsigned int vertexSize, unsigned int indexSize) {

  std::cout << "genBlock " << " vertexSize=" << vertexSize << " indexSize=" << indexSize << std::endl;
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

  bufferSize = indexSize;

  if (block.unified) {
    vulkan->createBuffer(bufferSize,
      VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
      block._indexBuffer, block._indexBufferMemory);
  }
  else {
    vulkan->createBuffer(bufferSize,
      VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
      block._indexBuffer, block._indexBufferMemory);

    vulkan->createBuffer(bufferSize,
      VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
      block.istagingBuffer, block.istagingBufferMemory);
  }

  block.ibufferSize = bufferSize;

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
    vkMapMemory(device, block._indexBufferMemory, 0, block.ibufferSize, 0, (void**)&block.idata);
  }
  else {
    vkMapMemory(device, block.stagingBufferMemory, 0, block.vbufferSize, 0, (void**)&block.vdata);
    vkMapMemory(device, block.istagingBufferMemory, 0, block.ibufferSize, 0, (void**)&block.idata);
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
    genBlock(nb, baseVertexBlockSize, baseIndexBlockSize);
    vb.push_back(nb);
  }
  currentBlock = 0;
  vb[0].currentVertex = 0;
  vb[0].currentIndex = 0;
}

void VertexManager::add(
  const std::vector<Vertex> & vertices,
  const std::vector<uint16_t> & indices,
  uint32_t & block,
  uint32_t & vertexOffset,
  uint32_t & vertexSize,
  uint32_t & indexOffset,
  uint32_t & indexSize
) {

  VkDevice device = vulkan->getDevice();
  char* data;
  VkDeviceSize bufferSize;
  vector<VertexBlock> & vb = blocks();
  if (vb.empty()) {
    VertexBlock nb;
    genBlock(nb, baseVertexBlockSize, baseIndexBlockSize);
    vb.push_back(nb);
  }
  VertexBlock & last = vb[(size_t)currentBlock];

  int reqVertexSize = last.currentVertex + sizeof(Vertex) * vertices.size();
  int reqIndexSize = last.currentIndex + sizeof(uint16_t) * indices.size();

  if (last.vbufferSize < reqVertexSize || last.ibufferSize < reqIndexSize) {

    std::cout << "buffer Over (" << currentBlock << ") vertexSize=" << last.vbufferSize << "/" << reqVertexSize
      << " indexSize=" << last.ibufferSize << "/" << reqIndexSize << std::endl;

    currentBlock++;
    if (currentBlock >= (int)vb.size()) {
      VertexBlock newBlock;
      genBlock(newBlock, baseVertexBlockSize + sizeof(Vertex) * vertices.size() * 2, baseIndexBlockSize + sizeof(uint16_t) * indices.size() * 2);
      vb.push_back(newBlock);
    }

    if (vb[(size_t)currentBlock].vbufferSize < reqVertexSize ||
      vb[(size_t)currentBlock].ibufferSize < reqIndexSize) {

      std::cout << "Used buffer Over (" << currentBlock << ") vertexSize=" << vb[(size_t)currentBlock].vbufferSize << "/" << reqVertexSize
        << " indexSize=" << vb[(size_t)currentBlock].ibufferSize << "/" << reqIndexSize << std::endl;


      vb[(size_t)currentBlock].freeBuffers(device);
      genBlock(vb[(size_t)currentBlock], reqVertexSize + baseVertexBlockSize, reqIndexSize + baseIndexBlockSize);
    }

    vb[(size_t)currentBlock].currentIndex = 0;
    vb[(size_t)currentBlock].currentVertex = 0;
    /* (No copy of the new block over the old one: the old line assigned through
       a reference that push_back may already have invalidated, and would have
       overwritten the previous block's handles when it had not.) */
  }

  // copy vertex buffer
  bufferSize = sizeof(Vertex) * vertices.size();
  memcpy(last.vdata + last.currentVertex, vertices.data(), (size_t)bufferSize);
  vertexOffset = last.currentVertex;
  last.currentVertex += bufferSize;

  // copy index buffer
  bufferSize = sizeof(indices[0]) * indices.size();
  memcpy(last.idata + last.currentIndex, indices.data(), (size_t)bufferSize);
  indexOffset = last.currentIndex;
  last.currentIndex += bufferSize;

  block = currentBlock;
  vertexSize = vertices.size();
  indexSize = indices.size();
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

    vkUnmapMemory(device, vb[(size_t)i].istagingBufferMemory);

    copyBuffer(commandBuffer,
      vb[(size_t)i].istagingBuffer,
      vb[(size_t)i]._indexBuffer,
      0, vb[(size_t)i].currentIndex);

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

    vkMapMemory(device, vb[(size_t)i].istagingBufferMemory, 0, vb[(size_t)i].ibufferSize, 0, (void**)&vb[(size_t)i].idata);

  }

}
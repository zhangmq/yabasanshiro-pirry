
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

#include "VulkanScene.h"
class VIDVulkan;

#include <iostream>

#include <vector>
using std::vector;

class VertexBlock {
public:
  VkBuffer _vertexBuffer = 0;
  VkDeviceMemory _vertexBufferMemory = 0;
  int vbufferSize = 0;

  VkBuffer _indexBuffer = 0;
  VkDeviceMemory _indexBufferMemory = 0;
  int ibufferSize = 0;

  VkBuffer stagingBuffer = 0;
  VkDeviceMemory stagingBufferMemory = 0;

  VkBuffer istagingBuffer = 0;
  VkDeviceMemory istagingBufferMemory = 0;

  unsigned int currentVertex = 0;
  unsigned int currentIndex = 0;

  //VkCommandBuffer commandBuffer;

  char * vdata;
  char * idata;

  /* True when _vertexBuffer/_indexBuffer are host-visible and written directly
     (unified memory); stagingBuffer/istagingBuffer are null then. */
  bool unified = false;

  void freeBuffers(VkDevice device) {


    vkDeviceWaitIdle(device);

#if 1 // Driver BUG??? can not free these memorys
    if (unified) {
      if (_vertexBufferMemory != 0) vkUnmapMemory(device, _vertexBufferMemory);
      if (_indexBufferMemory != 0) vkUnmapMemory(device, _indexBufferMemory);
    }
    else {
      std::cout << "freeBlock " << " stagingBuffer=" << stagingBuffer << " stagingBufferMemory=" << stagingBufferMemory << std::endl;
      if (stagingBufferMemory != 0) vkUnmapMemory(device, stagingBufferMemory);

      std::cout << "freeBlock " << " istagingBuffer=" << istagingBuffer << " istagingBufferMemory=" << istagingBufferMemory << std::endl;
      if (istagingBufferMemory != 0) vkUnmapMemory(device, istagingBufferMemory);
    }

    if (stagingBuffer != 0) {
      vkDestroyBuffer(device, stagingBuffer, nullptr);
      stagingBuffer = 0;
    }

    if (stagingBufferMemory != 0) {
      vkFreeMemory(device, stagingBufferMemory, nullptr);
      stagingBufferMemory = 0;
    }

    if (istagingBuffer != 0) {
      vkDestroyBuffer(device, istagingBuffer, nullptr);
      istagingBuffer = 0;
    }

    if (istagingBufferMemory != 0) {
      vkFreeMemory(device, istagingBufferMemory, nullptr);
      istagingBufferMemory = 0;
    }

    if (_vertexBuffer != 0) {
      vkDestroyBuffer(device, _vertexBuffer, nullptr);
      _vertexBuffer = 0;
    }
    if (_vertexBufferMemory != 0) {
      vkFreeMemory(device, _vertexBufferMemory, nullptr);
      _vertexBufferMemory = 0;
    }
    if (_indexBuffer != 0) {
      vkDestroyBuffer(device, _indexBuffer, nullptr);
      _indexBuffer = 0;
    }

    if (_indexBufferMemory != 0) {
      vkFreeMemory(device, _indexBufferMemory, nullptr);
      _indexBufferMemory = 0;
    }
#endif
    vbufferSize = 0;
    ibufferSize = 0;
  }
};


class VertexManager {
public:
  VertexManager(VIDVulkan * vulkan);
  ~VertexManager();
  void init(unsigned int vertexSize, unsigned int indexSize);
  void genBlock(VertexBlock & block, unsigned int vertexSize, unsigned int indexSize);
  void reset();
  void add(
    const std::vector<Vertex> & vertices,
    const std::vector<uint16_t> & indices,
    uint32_t & block,
    uint32_t & vertexOffset,
    uint32_t & vertexSize,
    uint32_t & indexOffset,
    uint32_t & indexSize
  );

  VkBuffer getVertexBuffer(int block) {
    return blocks()[(size_t)block]._vertexBuffer;
  }

  VkBuffer getIndexBuffer(int block) {
    return blocks()[(size_t)block]._indexBuffer;
  }

  void flush(VkCommandBuffer commandBuffer);

protected:

  VIDVulkan * vulkan;
  VkCommandPool commandPool;

  uint32_t baseVertexBlockSize;
  uint32_t baseIndexBlockSize;

  /* One set of blocks per frame the front end can have in flight, plus one: the
     CPU writes the vertex buffers directly on unified memory, so a set may only
     be rewritten once the frame that read it has finished.  reset() rotates the
     sets; the staging path is ordered by the queue and only pays the memory. */
  vector<vector<VertexBlock> > blockSets;
  unsigned int activeSet = 0;

  vector<VertexBlock> & blocks() { return blockSets[activeSet]; }

  int currentBlock = 0;

  void copyBuffer(VkCommandBuffer commandBuffer, VkBuffer srcBuffer, VkBuffer dstBuffer, uint32_t offset, VkDeviceSize size);

};

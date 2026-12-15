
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

  VkBuffer stagingBuffer = 0;
  VkDeviceMemory stagingBufferMemory = 0;

  unsigned int currentVertex = 0;

  //VkCommandBuffer commandBuffer;

  char * vdata;

  /* True when _vertexBuffer is host-visible and written directly (unified
     memory); stagingBuffer is null then. */
  bool unified = false;

  void freeBuffers(VkDevice device) {


    vkDeviceWaitIdle(device);

#if 1 // Driver BUG??? can not free these memorys
    if (unified) {
      if (_vertexBufferMemory != 0) vkUnmapMemory(device, _vertexBufferMemory);
    }
    else {
      std::cout << "freeBlock " << " stagingBuffer=" << stagingBuffer << " stagingBufferMemory=" << stagingBufferMemory << std::endl;
      if (stagingBufferMemory != 0) vkUnmapMemory(device, stagingBufferMemory);
    }

    if (stagingBuffer != 0) {
      vkDestroyBuffer(device, stagingBuffer, nullptr);
      stagingBuffer = 0;
    }

    if (stagingBufferMemory != 0) {
      vkFreeMemory(device, stagingBufferMemory, nullptr);
      stagingBufferMemory = 0;
    }

    if (_vertexBuffer != 0) {
      vkDestroyBuffer(device, _vertexBuffer, nullptr);
      _vertexBuffer = 0;
    }
    if (_vertexBufferMemory != 0) {
      vkFreeMemory(device, _vertexBufferMemory, nullptr);
      _vertexBufferMemory = 0;
    }
#endif
    vbufferSize = 0;
  }
};


class VertexManager {
public:
  VertexManager(VIDVulkan * vulkan);
  ~VertexManager();
  void init(unsigned int vertexSize);
  void genBlock(VertexBlock & block, unsigned int vertexSize);
  void reset();
  /* Appends `count` vertices straight from the caller's array.  There is no
     index list: every draw is a quad (four vertices) or a four-point patch, and
     the indices come from the one shared pattern below. */
  void add(
    const Vertex * vertices,
    size_t count,
    uint32_t & block,
    uint32_t & vertexOffset
  );

  VkBuffer getVertexBuffer(int block) {
    return blocks()[(size_t)block]._vertexBuffer;
  }

  /* The index buffer every quad draw shares: "0,1,2, 2,3,0" repeated, so the
     n-th quad of a draw is the four vertices at 4n and the pattern never has to
     be written per field.  Grows to hold `quads` quads (once, high-water mark)
     and is bound at offset 0, so a draw with N quads issues 6N indices.
     `quads` is lowered when the request does not fit the 16-bit index range:
     the caller has to draw the count it gets back, not the one it asked for. */
  VkBuffer getQuadIndexBuffer(uint32_t & quads);

  void flush(VkCommandBuffer commandBuffer);

protected:

  VIDVulkan * vulkan;
  VkCommandPool commandPool;

  uint32_t baseVertexBlockSize;

  /* One set of blocks per frame the front end can have in flight, plus one: the
     CPU writes the vertex buffers directly on unified memory, so a set may only
     be rewritten once the frame that read it has finished.  reset() rotates the
     sets; the staging path is ordered by the queue and only pays the memory. */
  vector<vector<VertexBlock> > blockSets;
  unsigned int activeSet = 0;

  vector<VertexBlock> & blocks() { return blockSets[activeSet]; }

  int currentBlock = 0;

  /* 16384 quads of four vertices is the whole uint16 range, and it is what any
     draw can address; the buffer is created once at that size. */
  static const uint32_t kMaxQuads = 65536 / 4;
  VkBuffer quadIndexBuffer = VK_NULL_HANDLE;
  VkDeviceMemory quadIndexBufferMemory = VK_NULL_HANDLE;

  void copyBuffer(VkCommandBuffer commandBuffer, VkBuffer srcBuffer, VkBuffer dstBuffer, uint32_t offset, VkDeviceSize size);

};

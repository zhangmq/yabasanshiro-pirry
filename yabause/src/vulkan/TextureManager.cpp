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

#include "TextureManager.h"
#include "VkGpuProf.h"
#include "VIDVulkan.h"
#include "vulkan/vulkan.hpp"

#include <cstdio>

/* The page stamps and the option live in the emulation side (yglcache.c, vdp1.cpp,
   libretro/engine/vdp2.cpp): the same bookkeeping the GLES renderer uses, so both
   paths agree on what "the source data did not change" means.  The option itself
   is parsed by the front end, which hands the value to YabSetTexcachePersist(). */
extern "C" int YabGetTexcachePersist(void);
extern "C" int YglRangeCleanFor(int unit, u32 srcaddr, u32 srclen, u32 gen);
extern u32 v1_wseq;
extern u32 v2_wseq;
extern u32 g_vdp2_char_bank_mask;
extern u32 g_vdp1_decode_gen;

TextureManager::~TextureManager() {
  const VkDevice device = vulkan->getDevice();

#ifndef __LIBRETRO__
  /* Standalone: nothing fences the queue for the staging buffer.  The libretro
     teardown idles the device once (VIDVulkan::deInit) before deleting this,
     and that is the only place the manager is destroyed, so a second wait here
     would only stall again. */
  vkQueueWaitIdle(vulkan->getVulkanQueue());
#endif

  if (_uploadFence != VK_NULL_HANDLE) {
    vkDestroyFence(device, _uploadFence, nullptr);
    _uploadFence = VK_NULL_HANDLE;
  }

  vkDestroyBuffer(device, stagingBuffer, nullptr);
  vkFreeMemory(device, stagingBufferMemory, nullptr);
  vkDestroySampler(device, _textureSampler, nullptr);
  vkDestroyImageView(device, _textureImageView, nullptr);
  vkDestroyImage(device, _textureImage, nullptr);
  vkFreeMemory(device, _textureImageMemory, nullptr);


  vkFreeCommandBuffers(device, commandPool, 1, &commandBuffer);
  vkDestroyCommandPool(device, commandPool, nullptr);
}

int TextureManager::init(unsigned int w, unsigned int h) {

  const VkDevice device = vulkan->getDevice();
  vk::Device d(device);

  _texture = (uint32_t*)createTextureImage(w, h); //(uint32_t*)malloc( w*h*4);
  _width = w;
  _height = h;
  reset();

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

  vkAllocateCommandBuffers(device, &allocInfo, &commandBuffer);

  VkSemaphoreCreateInfo semaphore_create_info{};
  semaphore_create_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
  vkCreateSemaphore(device, &semaphore_create_info, nullptr, &complete);

  /* Unsignalled and waited only when _uploadPending says a submission is out;
     creating it signalled would make the first vkQueueSubmit illegal. */
  VkFenceCreateInfo fence_create_info{};
  fence_create_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
  fence_create_info.flags = 0;
  vkCreateFence(device, &fence_create_info, nullptr, &_uploadFence);
  _uploadPending = false;

  return 0;
}

void TextureManager::waitUploads() {

  if (!_uploadPending || _uploadFence == VK_NULL_HANDLE) return;
  const VkDevice device = vulkan->getDevice();
  VkResult res = vkWaitForFences(device, 1, &_uploadFence, VK_TRUE, UINT64_MAX);
  if (res != VK_SUCCESS) {
    std::fprintf(stderr, "waitUploads: vkWaitForFences returned %d\n", (int)res);
  }
  vkResetFences(device, 1, &_uploadFence);
  _uploadPending = false;
}

bool TextureManager::persist() const {
#ifdef __LIBRETRO__
  return YabGetTexcachePersist() != 0;
#else
  /* The standalone keeps devMiyax's per-field behaviour: its own option means
     nothing to this renderer. */
  return false;
#endif
}

void TextureManager::flushCache() {
  _currentX = 0;
  _currentY = 0;
  _yMax = 0;
  _dirtyN = 0;
  _grow = 0;
  _growPrevY = 0;
  _freshAlloc = true;
  resetCache();
}

/* Field-start estimate of what this field will add, copied from the GLES path
   (vidogl.c, VIDogLVdp2DrawStart): growth is tracked as a decaying peak, and the
   atlas is flushed -- or grown -- before any quad of this field is generated,
   because the shader divides texture coordinates by the current atlas size. */
void TextureManager::predictGrowth() {
  const int ym = (int)_yMax;
  if (_growPrevY >= 0 && !_freshAlloc && ym >= _growPrevY) {
    const int dz = ym - _growPrevY;
    _grow = (dz > _grow) ? dz : (_grow - (_grow >> 6));
  }
  _freshAlloc = false;
  _growPrevY = ym;
  if ((int)_height - ym < _grow + (_grow >> 1) + 256) {
    _grow -= _grow >> 2;
    requestFlush();
    /* Flushes that keep coming within a few fields of each other mean the working
       set does not fit: grow here, where no queued quad refers to the old buffer
       yet (same rule as vidogl.c). */
    _flushSeq = (_atlFrame - _lastFlushFrame <= 3) ? _flushSeq + 1 : 0;
    _lastFlushFrame = _atlFrame;
    if (_flushSeq >= 4 && _height < 4096) {
      unsigned int nh = _height + 1024;
      if (nh > 4096) nh = 4096;
      realloc(_width, nh);
      _flushSeq = 0;
    }
  }
  _atlFrame++;
}

void TextureManager::reset() {
  if (persist()) {
    predictGrowth();
    if (_flushRequested) {
      _flushRequested = false;
      flushCache();
    }
    return;
  }
  _currentX = 0;
  _currentY = 0;
  _yMax = 0;
  _dirtyN = 0;
  resetCache();
}

void TextureManager::setSource(uint32_t srcaddr, uint32_t srclen, uint32_t srcaddr2, uint32_t srclen2, int unit) {
  _srcAddr = srcaddr; _srcLen = srclen;
  _srcAddr2 = srcaddr2; _srcLen2 = srclen2;
  _srcUnit = unit;
  if (unit == YGL_TEXSRC_VDP1) _srcGen = v1_wseq;
  else if (unit == YGL_TEXSRC_VDP2) _srcGen = v2_wseq;
  else _srcGen = 0;
  _srcBankmask = (unit == YGL_TEXSRC_VDP2) ? (uint8_t)g_vdp2_char_bank_mask : 0;
}

void TextureManager::setCharBankMask(uint32_t mask) {
  g_vdp2_char_bank_mask = mask;
}

void TextureManager::markDirty(unsigned int x, unsigned int y, unsigned int w, unsigned int h) {
  int x0, x1, y0, y1, i;
  if (!persist() || w == 0 || h == 0) return;
  x0 = (int)x; y0 = (int)y;
  x1 = (int)(x + w); y1 = (int)(y + h);
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > (int)_width) x1 = (int)_width;
  if (y1 > (int)_height) y1 = (int)_height;
  if (x0 >= x1 || y0 >= y1) return;

  if (_dirtyN >= 8) {   /* full: fall back to one rectangle over everything */
    for (i = 1; i < _dirtyN; i++) {
      if (_dirtyX0[i] < _dirtyX0[0]) _dirtyX0[0] = _dirtyX0[i];
      if (_dirtyY0[i] < _dirtyY0[0]) _dirtyY0[0] = _dirtyY0[i];
      if (_dirtyX1[i] > _dirtyX1[0]) _dirtyX1[0] = _dirtyX1[i];
      if (_dirtyY1[i] > _dirtyY1[0]) _dirtyY1[0] = _dirtyY1[i];
    }
    _dirtyN = 1;
  }
  _dirtyX0[_dirtyN] = x0; _dirtyY0[_dirtyN] = y0;
  _dirtyX1[_dirtyN] = x1; _dirtyY1[_dirtyN] = y1;
  _dirtyN++;
  mergeDirtyRects();
}

/* Rectangles that touch (up to 8 pixels of slack on either axis) are cheaper to
   upload as one box than to split into two copies. */
void TextureManager::mergeDirtyRects() {
  int i, j, changed = 1;
  while (changed) {
    changed = 0;
    for (i = 0; i < _dirtyN; i++) {
      for (j = i + 1; j < _dirtyN; j++) {
        if (_dirtyX0[j] <= _dirtyX1[i] + 8 && _dirtyX0[i] <= _dirtyX1[j] + 8 &&
            _dirtyY0[j] <= _dirtyY1[i] + 8 && _dirtyY0[i] <= _dirtyY1[j] + 8) {
          if (_dirtyX0[j] < _dirtyX0[i]) _dirtyX0[i] = _dirtyX0[j];
          if (_dirtyY0[j] < _dirtyY0[i]) _dirtyY0[i] = _dirtyY0[j];
          if (_dirtyX1[j] > _dirtyX1[i]) _dirtyX1[i] = _dirtyX1[j];
          if (_dirtyY1[j] > _dirtyY1[i]) _dirtyY1[i] = _dirtyY1[j];
          _dirtyX0[j] = _dirtyX0[_dirtyN - 1]; _dirtyY0[j] = _dirtyY0[_dirtyN - 1];
          _dirtyX1[j] = _dirtyX1[_dirtyN - 1]; _dirtyY1[j] = _dirtyY1[_dirtyN - 1];
          _dirtyN--; changed = 1; j = i;   /* re-check from this rectangle */
        }
      }
    }
  }
}

int TextureManager::slotLookup(uint64_t key, unsigned int w, unsigned int h, unsigned int * x, unsigned int * y, int mark_dirty) {
  TextureCache c;
  if (!persist()) return -1;
  setSource(0, ((uint32_t)w << 16) | ((uint32_t)h & 0xFFFF), 0, 0, YGL_TEXSRC_SLOT);
  if (1 == isCached(key, &c)) {
    *x = (unsigned int)c.x;
    *y = (unsigned int)c.y;
    if (mark_dirty) markDirty(*x, *y, w, h);
    return 1;
  }
  return 0;
}

void TextureManager::addSlot(uint64_t key, unsigned int x, unsigned int y) {
  TextureCache c;
  c.x = (float)x;
  c.y = (float)y;
  addCache(key, &c);
}

void TextureManager::realloc(unsigned int width, unsigned int height) {
  uint32_t * newtexture = (uint32_t*)reallocTextureImage(_texture, width, height);
  _width = width;
  _height = height;
  _texture = newtexture;
}

void TextureManager::allocate(CharTexture * output, unsigned int w, unsigned int h, unsigned int * x, unsigned int * y) {
  if (_width < w) {
    //YGLDEBUG("can't allocate texture: %dx%d\n", w, h);
    this->realloc(w, _height);
    this->allocate(output, w, h, x, y);
    return;
  }
  if ((_height - _currentY) < h) {
    //YGLDEBUG("can't allocate texture: %dx%d\n", w, h);
    this->realloc(_width, _height + 512);
    this->allocate(output, w, h, x, y);
    return;
  }

  if ((_width - _currentX) >= w) {
    markDirty(_currentX, _currentY, w, h);
    *x = _currentX;
    *y = _currentY;
    output->w = _width - w;
    output->textdata = _texture + _currentY * _width + _currentX;
    //yprintf("allocate %lx", (uintptr_t)output->textdata );
    _currentX += w;

    if ((_currentY + h) > _yMax) {
      _yMax = _currentY + h;
    }
  }
  else {
    _currentX = 0;
    _currentY = _yMax;
    this->allocate(output, w, h, x, y);
  }
}

void TextureManager::push() {

}

void TextureManager::pull() {

}

/* Same fold as YglgetHash (yglcache.c): VDP1 keys have constant low bits per
   scene, so the upper bits have to take part in the index. */
static inline uint32_t texcache_hash(uint64_t addr) {
  uint64_t h = (addr >> 4) ^ (addr >> 20) ^ (addr >> 36) ^ (addr >> 52);
  return (uint32_t)(h & (TextureManager::TEXCACHE_HASHSIZE - 1));   /* same as YglgetHash */
}

/* The pool is allocated once and handed out linearly, like the GLES path's
   CashLink: an entry is never freed individually, a reset drops them all. */
TextureManager::CacheNode * TextureManager::cacheNewNode(void) {
  if (_hashIndex >= (uint32_t)_hashNodes.size()) return NULL;
  return &_hashNodes[_hashIndex++];
}

int TextureManager::isCached(uint64_t addr, TextureCache * c) {
  if (_hashHeads.empty()) cacheAlloc();
  const uint32_t bucket = texcache_hash(addr);
  for (const CacheNode *at = _hashHeads[bucket]; at != NULL; at = at->next) {
    if (at->addr != addr) continue;
    /* Same checks, in the same order, as YglIsCached_in's persistence branch
       (yglcache.c): unit, then the source range's page stamps, then the VDP2
       character-bank mask, then the VDP1 SPCTL/CCCTL generation. */
    if (persist()) {
      if (at->unit != YGL_TEXSRC_NONE && _srcUnit != YGL_TEXSRC_NONE &&
          at->unit != (uint8_t)_srcUnit) {
        return 0;
      }
      if (at->unit == YGL_TEXSRC_SLOT) {
        if (at->srclen != _srcLen) return 0;
      }
      else if (!YglRangeCleanFor(at->unit, at->srcaddr, at->srclen, at->gen) ||
               (at->srclen2 != 0 &&
                !YglRangeCleanFor(at->unit, at->srcaddr2, at->srclen2, at->gen))) {
        return 0;
      }
      if (at->unit == YGL_TEXSRC_VDP2 && at->bankmask != _srcBankmask) return 0;
      if (at->unit == YGL_TEXSRC_VDP1 && at->decode_gen != g_vdp1_decode_gen) return 0;
    }
    c->addr = at->addr;
    c->x = at->x;
    c->y = at->y;
    return 1;
  }
  return 0;   /* not found */
}

void TextureManager::addCache(uint64_t addr, TextureCache * c) {
  if (_hashHeads.empty()) cacheAlloc();
  const uint32_t bucket = texcache_hash(addr);
  /* An entry with the same key is rewritten in place, whether it is still valid
     or not; otherwise a fresh node goes to the head of the chain. */
  for (CacheNode *at = _hashHeads[bucket]; at != NULL; at = at->next) {
    if (at->addr == addr) {
      at->x = c->x;
      at->y = c->y;
      at->srcaddr = _srcAddr; at->srclen = _srcLen;
      at->srcaddr2 = _srcAddr2; at->srclen2 = _srcLen2;
      at->gen = _srcGen;
      at->unit = (uint8_t)_srcUnit;
      at->bankmask = _srcBankmask;
      at->decode_gen = g_vdp1_decode_gen;
      return;
    }
  }
  CacheNode *add = cacheNewNode();
  if (add == NULL) {
    /* Pool exhausted: the GLES path asks for an atlas flush here; dropping the
       cache has the same effect for us (every lookup misses, the tiles are
       re-decoded, and the atlas allocator does its own flushing). */
    resetCache();
    add = cacheNewNode();
    if (add == NULL) return;
  }
  add->addr = addr;
  add->x = c->x;
  add->y = c->y;
  add->srcaddr = _srcAddr; add->srclen = _srcLen;
  add->srcaddr2 = _srcAddr2; add->srclen2 = _srcLen2;
  add->gen = _srcGen;
  add->unit = (uint8_t)_srcUnit;
  add->bankmask = _srcBankmask;
  add->decode_gen = g_vdp1_decode_gen;
  add->next = _hashHeads[bucket];
  _hashHeads[bucket] = add;
}

void TextureManager::cacheAlloc(void) {
  _hashNodes.assign((size_t)TEXCACHE_HASHSIZE * 2, CacheNode());
  _hashHeads.assign(TEXCACHE_HASHSIZE, (CacheNode *)NULL);
  _hashIndex = 0;
}

void TextureManager::resetCache(void) {
  /* Same as YglCacheReset: drop every chain and rewind the pool. */
  if (_hashHeads.empty()) return;
  memset(_hashHeads.data(), 0, sizeof(CacheNode *) * (size_t)_hashHeads.size());
  _hashIndex = 0;
}

void * TextureManager::createTextureImage(int texWidth, int texHeight) {

  const VkDevice device = vulkan->getDevice();
  if (device == VK_NULL_HANDLE) return NULL;

  VkDeviceSize imageSize = texWidth * texHeight * 4;

  char * pixels = (char*)malloc(texWidth * texHeight * 4);
  memset(pixels, 0, texWidth * texHeight * 4);

  vulkan->createBuffer(imageSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, stagingBuffer, stagingBufferMemory);
  vkMapMemory(device, stagingBufferMemory, 0, imageSize, 0, &imageBuffer);
  memcpy(imageBuffer, pixels, static_cast<size_t>(imageSize));
  vkUnmapMemory(device, stagingBufferMemory);
  //stbi_image_free(pixels);

  vulkan->createImage(texWidth, texHeight, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_OPTIMAL,
    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, _textureImage, _textureImageMemory);
  vulkan->transitionImageLayout(_textureImage, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  vulkan->copyBufferToImage(stagingBuffer, _textureImage, static_cast<uint32_t>(texWidth), static_cast<uint32_t>(texHeight));
  vulkan->transitionImageLayout(_textureImage, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  free(pixels);

  vkMapMemory(device, stagingBufferMemory, 0, VK_WHOLE_SIZE, 0, &imageBuffer);
  //yprintf("createTextureImage vkMapMemory %lx", (uintptr_t)imageBuffer);

  VkImageViewCreateInfo viewInfo = {};
  viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  viewInfo.image = _textureImage;
  viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
  viewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
  viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  viewInfo.subresourceRange.baseMipLevel = 0;
  viewInfo.subresourceRange.levelCount = 1;
  viewInfo.subresourceRange.baseArrayLayer = 0;
  viewInfo.subresourceRange.layerCount = 1;

  if (vkCreateImageView(device, &viewInfo, nullptr, &_textureImageView) != VK_SUCCESS) {
    throw std::runtime_error("failed to create texture image view!");
  }

  VkSamplerCreateInfo samplerInfo = {};
  samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  samplerInfo.magFilter = VK_FILTER_NEAREST;
  samplerInfo.minFilter = VK_FILTER_NEAREST;
  samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  samplerInfo.anisotropyEnable = VK_FALSE;
  //samplerInfo.maxAnisotropy = 16;
  samplerInfo.borderColor = VK_BORDER_COLOR_INT_OPAQUE_BLACK;
  samplerInfo.unnormalizedCoordinates = VK_FALSE;
  samplerInfo.compareEnable = VK_FALSE;
  samplerInfo.compareOp = VK_COMPARE_OP_ALWAYS;
  samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  samplerInfo.mipLodBias = 0.0f;
  samplerInfo.minLod = 0.0f;
  samplerInfo.maxLod = 0.0f;
  if (vkCreateSampler(device, &samplerInfo, nullptr, &_textureSampler) != VK_SUCCESS) {
    throw std::runtime_error("failed to create texture sampler!");
  }

  this->texwidth = texWidth;
  this->texheight = texHeight;

  return imageBuffer;

}

#include <iostream>


void * TextureManager::reallocTextureImage(void * pixels, int texWidth, int texHeight) {

  std::cout << "reallocTextureImage height:" << texHeight << std::endl;
  /* This frees the image the GPU (and the field still in flight) may be reading
     and re-uploads the whole buffer, so drain first; it only runs when the atlas
     has to grow, which is rare. */
  waitUploads();
  if (vulkan->getDevice() != VK_NULL_HANDLE) vkDeviceWaitIdle(vulkan->getDevice());
  _dirtyN = 0;

  const VkDevice device = vulkan->getDevice();
  if (device == VK_NULL_HANDLE) return NULL;


  VkDeviceSize imageSize = texWidth * texHeight * 4;

  char * newpixels = (char*)malloc(texWidth * texHeight * 4);
  for (int i = 0; i < this->texheight; i++) {
    char * newrow = &newpixels[i*texWidth * 4];
    char * oldrow = &((char*)pixels)[i*this->texwidth * 4];
    for (int j = 0; j < this->texwidth * 4; j++) {
      newrow[j] = oldrow[j];
    }
  }

  vkUnmapMemory(device, stagingBufferMemory);
  vkDestroyBuffer(device, stagingBuffer, nullptr);
  vkFreeMemory(device, stagingBufferMemory, nullptr);


  vulkan->createBuffer(imageSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, stagingBuffer, stagingBufferMemory);
  vkMapMemory(device, stagingBufferMemory, 0, imageSize, 0, &imageBuffer);
  memcpy(imageBuffer, newpixels, static_cast<size_t>(imageSize));
  vkUnmapMemory(device, stagingBufferMemory);

  vkDestroyImage(device, _textureImage, nullptr);
  vkFreeMemory(device, _textureImageMemory, nullptr);
  vulkan->createImage(texWidth, texHeight, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_OPTIMAL,
    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, _textureImage, _textureImageMemory);
  vulkan->transitionImageLayout(_textureImage, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  vulkan->copyBufferToImage(stagingBuffer, _textureImage, static_cast<uint32_t>(texWidth), static_cast<uint32_t>(texHeight));
  vulkan->transitionImageLayout(_textureImage, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  free(newpixels);

  vkMapMemory(device, stagingBufferMemory, 0, VK_WHOLE_SIZE, 0, &imageBuffer);
  //yprintf("reallocTextureImage vkMapMemory %lx", (uintptr_t)imageBuffer);

  vkDestroyImageView(device, _textureImageView, nullptr);
  VkImageViewCreateInfo viewInfo = {};
  viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  viewInfo.image = _textureImage;
  viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
  viewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
  viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  viewInfo.subresourceRange.baseMipLevel = 0;
  viewInfo.subresourceRange.levelCount = 1;
  viewInfo.subresourceRange.baseArrayLayer = 0;
  viewInfo.subresourceRange.layerCount = 1;

  if (vkCreateImageView(device, &viewInfo, nullptr, &_textureImageView) != VK_SUCCESS) {
    throw std::runtime_error("failed to create texture image view!");
  }

  this->texwidth = texWidth;
  this->texheight = texHeight;


  return imageBuffer;

}


void TextureManager::updateTextureImage(const std::function<void(VkCommandBuffer commandBuffer)>& f) {

  const VkDevice device = vulkan->getDevice();
  if (device == VK_NULL_HANDLE) return;


  VkDeviceSize imageSize = _width * _height * 4;

  /* Fail-safe: the field boundary (VIDVulkan::Sync) is what normally waits this,
     and it always runs before the next field writes the staging buffers.  If a
     caller ever gets here with the previous submission still out, re-beginning
     the one command buffer would be illegal, so wait instead. */
  if (_uploadPending) { const double tw_ = VkGpuProf::nowMs(); waitUploads(); VkGpuProf::cpuAdd(5, VkGpuProf::nowMs() - tw_); }

  vkUnmapMemory(device, stagingBufferMemory);


  VkCommandBufferBeginInfo beginInfo = {};
  beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  //beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(commandBuffer, &beginInfo);
  VkGpuProf::uploadBegin(commandBuffer);

  //------------------------------------------------------------------------
  /* TEMPORARY probe (YAB_VK_UPBYTES=1): how many rectangles the atlas copy
     commands per field and how many bytes they move.  The upload submission is
     a fixed cost of the Vulkan path -- the GL path uploads inline -- so the
     volume is what decides whether it is a copy cost or a per-submit cost. */
  static int upb_on = -1;
  if (upb_on < 0) { const char *e = getenv("YAB_VK_UPBYTES"); upb_on = (e != NULL && e[0] == '1'); }
  long long upb_bytes = 0;
  unsigned upb_regions = 0;

  /* Rows to copy: with persistence on, only the bands this field wrote; otherwise
     the whole 0.._yMax range, exactly as before. */
  int copyX0[8], copyY0[8], copyX1[8], copyY1[8], copyN = 0;
  if (persist()) {
    int i;
    for (i = 0; i < _dirtyN; i++) {
      copyX0[copyN] = _dirtyX0[i]; copyY0[copyN] = _dirtyY0[i];
      copyX1[copyN] = _dirtyX1[i]; copyY1[copyN] = _dirtyY1[i];
      copyN++;
    }
    _dirtyN = 0;
  }
  else if (this->_yMax > 0) {
    copyX0[0] = 0; copyY0[0] = 0; copyX1[0] = (int)_width; copyY1[0] = (int)this->_yMax; copyN = 1;
  }

  if (copyN > 0) {

    VkPipelineStageFlags sourceStage;
    VkPipelineStageFlags destinationStage;

    VkImageLayout oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkImageLayout newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

    VkImageMemoryBarrier barrier = {};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = _textureImage;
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

    for (int ci = 0; ci < copyN; ci++) {
      int x0 = copyX0[ci], x1 = copyX1[ci], y0 = copyY0[ci], y1 = copyY1[ci];
      if (x0 < 0) x0 = 0;
      if (y0 < 0) y0 = 0;
      if (x1 > (int)_width) x1 = (int)_width;
      if (y1 > (int)_height) y1 = (int)_height;
      if (x0 >= x1 || y0 >= y1) continue;
      VkBufferImageCopy region = {};
      /* The staging buffer holds the whole atlas, so rows stay _width apart even
         when only a slot's columns are copied. */
      region.bufferOffset = ((VkDeviceSize)y0 * _width + (VkDeviceSize)x0) * 4;
      region.bufferRowLength = _width;
      region.bufferImageHeight = 0;

      region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      region.imageSubresource.mipLevel = 0;
      region.imageSubresource.baseArrayLayer = 0;
      region.imageSubresource.layerCount = 1;

      region.imageOffset = { x0, y0, 0 };
      region.imageExtent = {
        (uint32_t)(x1 - x0),
        (uint32_t)(y1 - y0),
        1
      };
      upb_bytes += (long long)(x1 - x0) * (y1 - y0) * 4;
      upb_regions++;
      vkCmdCopyBufferToImage(
        commandBuffer,
        stagingBuffer,
        _textureImage,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &region
      );
    }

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
  }

  VkGpuProf::uploadCopyEnd(commandBuffer);

  f(commandBuffer);


  VkGpuProf::uploadEnd(commandBuffer);
  vkEndCommandBuffer(commandBuffer);
  VkSubmitInfo submitInfo = {};
  submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submitInfo.commandBufferCount = 1;
  submitInfo.pCommandBuffers = &commandBuffer;
  submitInfo.signalSemaphoreCount = 0; //1;
  submitInfo.pSignalSemaphores = nullptr; // (VkSemaphore*)&complete;
  yabLibretroVkQueueSubmit(vulkan->getVulkanQueue(), 1, &submitInfo, _uploadFence);
  _uploadPending = (_uploadFence != VK_NULL_HANDLE);

//  vkQueueWaitIdle(vulkan->getVulkanQueue());
  //vkDeviceWaitIdle(device);

  vkMapMemory(device, stagingBufferMemory, 0, VK_WHOLE_SIZE, 0, &imageBuffer);
  //yprintf("vkMapMemory %lx to %lx", (uintptr_t)imageBuffer, (uintptr_t)imageBuffer + imageSize);

  _texture = (unsigned int *)imageBuffer;

  /* TEMPORARY probe (YAB_VK_UPBYTES=1): one line per 240 fields. */
  if (upb_on) {
    static unsigned upb_fields;
    static long long upb_total;
    static unsigned upb_rtotal;
    upb_fields++;
    upb_total += upb_bytes;
    upb_rtotal += upb_regions;
    if (upb_fields % 240 == 0)
      LOG_INFO("upbytes: fields=%u regions=%.2f bytes=%.0f atlas=%dx%d persist=%d",
               upb_fields, (double)upb_rtotal / 240.0, (double)upb_total / 240.0,
               (int)_width, (int)_height, persist() ? 1 : 0);
    if (upb_fields % 240 == 0) { upb_total = 0; upb_rtotal = 0; }
  }
}


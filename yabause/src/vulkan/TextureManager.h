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

#include <unordered_map>
#include <vulkan/vulkan.h>
#include <functional>

class CharTexture {
public:
  uint32_t * textdata = nullptr;
  uint32_t w = 0;
};

class TextureCache {
public:
  uint64_t addr = 0;
  float x = 0.0f;
  float y = 0.0f;
  /* Persistence bookkeeping, one for one with YglCacheHash (ygl.h): the range of
     emulated VRAM the texels were decoded from, the write-sequence generation it
     was decoded at, which unit it came from, the VDP2 character-bank mask and the
     SPCTL/CCCTL generation (both are baked into the texels and change without any
     VRAM write). Only consulted when persistence is on. */
  uint32_t srcaddr = 0;
  uint32_t srclen = 0;
  uint32_t srcaddr2 = 0;
  uint32_t srclen2 = 0;
  uint32_t gen = 0;
  uint32_t decode_gen = 0;
  uint8_t unit = 0;
  uint8_t bankmask = 0;
};

class VIDVulkan;

class TextureManager {
protected:
  unsigned int _currentX = 0;
  unsigned int _currentY = 0;
  unsigned int _yMax = 0;
  /* Upload bookkeeping: the rectangles this field has written, as at most eight
     (same merge rule as the GLES side, see YglTMDirtyRectXY). Only used while
     persistence is on; otherwise the whole 0.._yMax range is copied, exactly as
     before. Keeping the columns as well as the rows matters because a slot is
     narrower than the atlas: a row band alone copies the unused right part of
     every row. */
  int _dirtyX0[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
  int _dirtyY0[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
  int _dirtyX1[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
  int _dirtyY1[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
  int _dirtyN = 0;
  bool _flushRequested = false;
  /* Atlas growth predictor (port of vidogl.c's field-start estimate): growth per
     field as a decaying peak, so the atlas is grown or flushed at the field
     boundary instead of from inside a field, where quads already generated would
     sample the wrong place (the shader divides by u_texsize). */
  int _grow = 0;
  int _growPrevY = -1;
  bool _freshAlloc = false;
  unsigned _atlFrame = 0;
  unsigned _flushSeq = 0;
  unsigned _lastFlushFrame = 0xFFFFFFFFu;
  /* Range of the decode about to be registered; set by the caller right before
     isCached()/addCache(), mirroring YglCacheSetSource(). */
  uint32_t _srcAddr = 0, _srcLen = 0, _srcAddr2 = 0, _srcLen2 = 0, _srcGen = 0;
  int _srcUnit = 0;
  uint8_t _srcBankmask = 0;
  unsigned int * _texture = nullptr;
  unsigned int _width = 0;
  unsigned int _height = 0;
public:
  /* Tile cache: the structure *and* the implementation of the GLES path
     (yglcache.c / ygl.h) -- a bucket array of head pointers plus a preallocated
     node pool, chained, with no allocation on the lookup path.  A per-cell lookup
     happens about ten thousand times per field (VIDVulkan::drawPattern), and the
     GLES shape was measured ~12 ns cheaper per lookup than the std::unordered_map
     this used to be (that one pays a node heap walk on every hit).  The sizes are
     the ones the GLES path has been running with in production. */
  enum { TEXCACHE_HASHSIZE = 0xFFFF };
  struct CacheNode {
    uint64_t addr;
    float x;
    float y;
    CacheNode * next;
    uint32_t srcaddr, srclen, srcaddr2, srclen2, gen;
    uint32_t decode_gen;
    uint8_t bankmask;
    uint8_t unit;
  };
  std::vector<CacheNode> _hashNodes;    /* TEXCACHE_HASHSIZE * 2, first use */
  std::vector<CacheNode *> _hashHeads;  /* TEXCACHE_HASHSIZE buckets, first use */
  uint32_t _hashIndex = 0;
  CacheNode * cacheNewNode(void);
  void cacheAlloc(void);
private:
  VIDVulkan * vulkan;
  /* updateTextureImage() records the field's uploads (atlas copy + the vertex
     and index flushes) into one command buffer and remaps the staging buffers
     right afterwards.  The next field's CPU writes must not touch that memory,
     and the command buffer must not be re-begun, until the submission has
     executed -- exactly the rule the GLES path keeps with a fence after the
     atlas upload (see VIDOGLSync in ygles.c). */
  VkFence _uploadFence = VK_NULL_HANDLE;
  bool _uploadPending = false;
public:
  TextureManager(VIDVulkan * vulkan) {
    this->vulkan = vulkan;
  }

  virtual ~TextureManager();
  int init(unsigned int w, unsigned int h);
  void reset();
  /* True when the atlas is allowed to survive the field: the renderer's
     persistence option is on and this build is the libretro one (the standalone
     keeps its original per-field behaviour). */
  bool persist() const;
  /* Source range of the next decode (see YglCacheSetSource) and the VDP2
     character-bank mask it is decoded with (see yglcache.c). */
  void setSource(uint32_t srcaddr, uint32_t srclen, uint32_t srcaddr2, uint32_t srclen2, int unit);
  void setCharBankMask(uint32_t mask);
  /* Marks the rectangle (x, y, w, h) as written this field; used by
     updateTextureImage(). */
  void markDirty(unsigned int x, unsigned int y, unsigned int w, unsigned int h);
  /* Merges dirty rectangles that touch within 8 pixels; called after every add. */
  void mergeDirtyRects();
  void requestFlush() { _flushRequested = true; }
  /* Fixed-position slot for full-frame content that is rewritten every field
     (port of YglQuadSlot): 1 = hit, the caller must rebuild texdata at (x,y) and
     raster again; 0 = miss, the caller allocates and then calls addSlot();
     -1 = persistence off, the caller uses its normal path.  mark_dirty = 0 is
     used when the raster is skipped (the stored rows are still valid). */
  int slotLookup(uint64_t key, unsigned int w, unsigned int h, unsigned int * x, unsigned int * y,
                 int mark_dirty = 1);
  void addSlot(uint64_t key, unsigned int x, unsigned int y);
  unsigned int getWidth() const { return _width; }
  unsigned int getHeight() const { return _height; }
  unsigned int getYMax() const { return _yMax; }
  void realloc(unsigned int width, unsigned int height);
  void allocate(CharTexture *, unsigned int, unsigned int, unsigned int *, unsigned int *);
  void push();
  void pull();
  /* Blocks until the last updateTextureImage() submission has finished, so the
     caller may remap/rewrite the staging buffers and record the command buffer
     again.  Called once per field from VIDVulkan::Sync(); a no-op when nothing
     is pending. */
  void waitUploads();

  int isCached(uint64_t, TextureCache *);
  void addCache(uint64_t, TextureCache *);
  void resetCache();

  void * data() { return (void*)_texture; }


  VkImageView geTextureImageView() {
    return _textureImageView;
  }

  VkSampler getTextureSampler() {
    return _textureSampler;
  }

  VkSemaphore getCompleteSemaphore() {
    return VK_NULL_HANDLE; // complete;
  }

  void * createTextureImage(int texWidth, int texHeight);
  void * reallocTextureImage(void * pixels, int texWidth, int texHeight);

  void updateTextureImage(const std::function<void(VkCommandBuffer commandBuffer)>& f);

  VkImage _textureImage;
  VkDeviceMemory _textureImageMemory;
  VkImageView _textureImageView;
  VkSampler _textureSampler;

  int texwidth;
  int texheight;

  VkBuffer stagingBuffer;
  VkDeviceMemory stagingBufferMemory;
  void* imageBuffer;

  VkCommandPool commandPool;
  VkCommandBuffer commandBuffer;

  VkSemaphore complete;

protected:
  void flushCache();
  void predictGrowth();
};

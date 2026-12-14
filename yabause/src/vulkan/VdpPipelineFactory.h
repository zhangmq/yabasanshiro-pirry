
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

#include "ygl.h"
#include "VulkanScene.h"

#include <map>
#include <vector>
using std::map;
using std::vector;

class VdpPipeline;
struct VdpPipelineShared;
class VIDVulkan;
class TextureManager;
class VertexManager;

class VdpPipelineFactory {
public:
  VdpPipelineFactory();
  ~VdpPipelineFactory();

  VdpPipeline * getPipeline(
    YglPipelineId id,
    VIDVulkan * vulkan,
    TextureManager * tm,
    VertexManager * vm
  );

  /* Shader-table enumeration (YAB_VK_SHADERDUMP_ALL / the build-time text
     collector): builds every pipeline id the factory can create and dumps its
     texts, without creating any Vulkan object (the constructors only fill the
     text strings).  Ids without a dedicated class are reported and counted. */
  void dumpAllShaderTexts(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm);

  void setRenderPath(VkRenderPass renderPass) {
    if (this->renderPass != renderPass) {
      /* The pipelines are created against one render pass; a different one makes
         every shared entry unusable (see VdpPipelineShared). */
      this->renderPass = renderPass;
      dicardAllPielines();
    }
  }
  void garbage(VdpPipeline * p);

  void dicardAllPielines();

protected:

  VdpPipeline * findInGarbage(YglPipelineId id);

  /* The shared pipeline for an id, created empty on first use.  getPipeline()
     hands it to the object it is about to build, and the object either fills it
     in (first object of the id) or borrows what is in it. */
  VdpPipelineShared * getShared(YglPipelineId id);

  vector<VdpPipeline*> garbageCollction;
  map<int, VdpPipelineShared*> sharedPipelines;

  VkRenderPass renderPass = VK_NULL_HANDLE;
  /* Set while dumping texts: the objects are only built to read their strings,
     so getPipeline() must not go on to create a Vulkan pipeline (which needs a
     device the collector deliberately does not have). */
  bool text_only = false;
  /* Remembered so the destructor can destroy the shared pipelines without
     holding on to the renderer. */
  VkDevice vk_device = VK_NULL_HANDLE;
};
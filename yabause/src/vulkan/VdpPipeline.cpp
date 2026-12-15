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

#include "VdpPipeline.h"
#include "Renderer.h"
#include "../yab_probe.h"
#include "VkGpuProf.h"

/* TEMPORARY probe: pipeline creation cost, aggregated over every site. */
double yab_pipe_ms = 0.0;
int yab_pipe_n = 0;

#include "VIDVulkan.h"
#include "TextureManager.h"
#include "VertexManager.h"
#include "VulkanTools.h"
#include "VkShaderTexts.h"
#include "VkShaderAot.h"
#include "VkShaderCompile.h"
#include "../libretro/log.h"

#include <chrono>
#include <cstring>

#include <iostream>
using std::cout;


const int VdpPipeline::bindIdTexture = 1;
const int VdpPipeline::bindIdColorRam = 2;
const int VdpPipeline::bindIdFbo = 2;
const int VdpPipeline::bindIdLine = 3;

/* The programs a VDP2 layer is drawn with (see VIDVulkan::genPolygon and
   genPolygonRbg0, which select from exactly this set).  Used by the
   YAB_VK_FORCE_BACKFRAG probe, which may only replace these: the sprite, back
   and effect-blit pipelines take their inputs from other vertex programs. */
static bool isVdp2LayerProgram(int id) {
  switch (id) {
  case PG_NORMAL:
  case PG_NORMAL_DSTALPHA:
  case PG_VDP2_NOBLEND:
  case PG_VDP2_ADDBLEND:
  case PG_VDP2_NOBLEND_CRAM:
  case PG_VDP2_ADDCOLOR_CRAM:
  case PG_VDP2_NORMAL_CRAM:
  case PG_VDP2_NORMAL_CRAM_DSTALPHA:
  case PG_VDP2_CRAM_SPECIAL_PRIORITY:
  case PG_VDP2_NORMAL_CRAM_SPECIAL_PRIORITY_COLOROFFSET:
  case PG_VDP2_RBG_CRAM_LINE:
  case PG_LINECOLOR_INSERT:
  case PG_LINECOLOR_INSERT_CRAM:
  case PG_LINECOLOR_INSERT_DESTALPHA:
  case PG_LINECOLOR_INSERT_DESTALPHA_CRAM:
    return true;
  default:
    return false;
  }
}



ShaderManager::~ShaderManager() {
  VkShaderAotReport();
  const VkDevice device = vulkan->getDevice();
  for (auto &entry : shaders) {
    vkDestroyShaderModule(device, entry.second, nullptr);
  }
}



std::string ShaderManager::get_shader_header() {
#if defined(ANDROID)
    return "#version 310 es\n precision highp float; \n precision highp int;\n #extension GL_ANDROID_extension_pack_es31a : enable \n ";
#else
    return "#version 450\n";
#endif
}

VkShaderModule ShaderManager::getOrCompileShader(const string & code, int type) {
    const VkDevice device = vulkan->getDevice();

    string target = get_shader_header() + code;
    string key = std::to_string(type) + "|" + target;

    auto it = shaders.find(key);
    if (it != shaders.end())
      return it->second;

    /* A prebuilt module for exactly this text and stage: shaderc is only a
       fallback for shaders the table does not cover. */
    const uint32_t * spirv = NULL;
    uint32_t spirv_words = 0;
    std::vector<uint32_t> data;

    if (VkShaderAotFind(type, target.c_str(), target.size(), &spirv, &spirv_words) == 0) {
      long long compiled_ms = 0;
      if (VkShaderCompileToSpirv(type, target, "VdpPipeline", &data, &compiled_ms) == 0) {
        throw std::runtime_error("failed to create shader module!");
      }
      LOGI("shader module #%d (stage %d, %u bytes, %lld ms)", ++compile_count, type,
           (unsigned)target.size(), compiled_ms);
      spirv = data.data();
      spirv_words = (uint32_t)data.size();
    }

    VkShaderModuleCreateInfo createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    createInfo.codeSize = spirv_words * sizeof(uint32_t);
    createInfo.pCode = spirv;
    VkShaderModule shaderModule;
    if (vkCreateShaderModule(device, &createInfo, nullptr, &shaderModule) != VK_SUCCESS) {
      throw std::runtime_error("failed to create shader module!");
    }
    shaders[key] = shaderModule;
    return shaderModule;
}

ShaderManager * ShaderManager::instance = nullptr;


VdpPipeline::VdpPipeline(
  VIDVulkan * vulkan,
  TextureManager * tm,
  VertexManager * vm

) {

  bwin0 = 0;
  logwin0 = 0;
  bwin1 = 0;
  logwin1 = 0;
  winmode = -1;

  vertexShaderName = VkShaderTexts::pipelineVertex();

  //fragShaderName = "./shaders/shader.frag.spv";

  bindid.clear();
  bindid.push_back(bindIdTexture);

  fragShaderName = VkShaderTexts::pipelineFrag();

  prgid = PG_NORMAL;
  _fragShaderModule = 0;
  _vertShaderModule = 0;

  _descriptorPool = 0;
  _descriptorSetLayout = 0;
  _pipelineLayout = 0;
  _graphicsPipeline = 0;

  this->vulkan = vulkan;
  this->tm = tm;
  this->vm = vm;

}

VdpPipeline::~VdpPipeline() {

  VkDevice device = vulkan->getDevice();

  /* Whether this object owns its layouts/pipeline has to be captured before the
     borrow is released: releasing the last reference also destroys them. */
  const bool owns_own_objects = (shared == NULL);
  if (shared != NULL) {
    VdpPipelineSharedRelease(shared);
    shared = NULL;
  }

  /* Only the per-object state is destroyed here.  The descriptor set layout, the
     pipeline layout and the pipeline belong to the factory's shared entry (see
     VdpPipelineShared), which is what lets a whole field's worth of objects --
     one per pipeline switch -- share one compiled pipeline. */
  if (_descriptorPool != VK_NULL_HANDLE) {
    vkDestroyDescriptorPool(device, _descriptorPool, nullptr);
    _descriptorPool = VK_NULL_HANDLE;
  }

  if (_uniformBuffer != VK_NULL_HANDLE) {
    vkDestroyBuffer(device, _uniformBuffer, nullptr);
    _uniformBuffer = VK_NULL_HANDLE;
  }
  if (_uniformBufferMemory != VK_NULL_HANDLE) {
    vkFreeMemory(device, _uniformBufferMemory, nullptr);
    _uniformBufferMemory = VK_NULL_HANDLE;
  }

  if (owns_own_objects) {
    /* Built for itself (the back pipeline and the ones outside the factory):
       this object still owns them. */
    if (_descriptorSetLayout != VK_NULL_HANDLE) {
      vkDestroyDescriptorSetLayout(device, _descriptorSetLayout, nullptr);
      _descriptorSetLayout = VK_NULL_HANDLE;
    }
    if (_pipelineLayout != VK_NULL_HANDLE) {
      vkDestroyPipelineLayout(device, _pipelineLayout, nullptr);
      _pipelineLayout = VK_NULL_HANDLE;
    }
    if (_graphicsPipeline != VK_NULL_HANDLE) {
      vkDestroyPipeline(device, _graphicsPipeline, nullptr);
      _graphicsPipeline = VK_NULL_HANDLE;
    }
    for (std::map<std::pair<VkRenderPass, int>, VkPipeline>::iterator it = _ownVariants.begin();
         it != _ownVariants.end(); ++it) {
      if (it->second != VK_NULL_HANDLE) vkDestroyPipeline(device, it->second, nullptr);
    }
    _ownVariants.clear();
  }

#if 0
  if (_fragShaderModule != VK_NULL_HANDLE) {
    vkDestroyShaderModule(device, _fragShaderModule, nullptr);
    _fragShaderModule = VK_NULL_HANDLE;
  }

  if (_vertShaderModule != VK_NULL_HANDLE) {
    vkDestroyShaderModule(device, _vertShaderModule, nullptr);
    _vertShaderModule = VK_NULL_HANDLE;
  }
#endif

}

void VdpPipeline::dumpShaderTexts() {
  const std::string hdr = get_shader_header();
  auto dump = [&](int stage, const std::string & code) {
    if (code.empty()) return;
    const std::string target = hdr + code;
    VkShaderAotDumpText(stage, target.c_str(), target.size());
  };
  dump(VKSC_VERTEX, vertexShaderName);
  dump(VKSC_FRAGMENT, fragShaderName);
  dump(VKSC_TESS_CONTROL, tessControll);
  dump(VKSC_TESS_EVALUATION, tessEvaluation);
  dump(VKSC_GEOMETRY, geometry);
}

std::string VdpPipeline::get_shader_header() {
  return "#version 450\n";
}

VkShaderModule VdpPipeline::compileShader(const string & code, int type) {
  ShaderManager * sm = ShaderManager::getInstance();
  sm->setVulkan(vulkan);
  return sm->getOrCompileShader(code, type);
}

void VdpPipeline::addVertices(const Vertex * v, uint32_t count) {
  if (v == NULL || count == 0) return;
  const size_t need = (size_t)vertexCount + count;
  if (need > vertices.size()) {
    /* Grow by doubling from one field's usual layer size (64 quads) up to the
       high-water mark; the objects are pooled, so this happens once per object
       and then the copy below is the whole cost of a quad. */
    size_t capacity = vertices.empty() ? 256u : vertices.size();
    while (capacity < need) capacity *= 2;
    vertices.resize(capacity);
  }
  memcpy(&vertices[vertexCount], v, sizeof(Vertex) * count);
  vertexCount += count;
}

void VdpPipeline::moveToVertexBuffer() {
  if (vertexCount > 0) {
    vm->add(vertexData(), vertexCount, vectexBlock, vertexOffset);
  }
}

/* Uniform ring depth, per pipeline object: one slot per draw of that object.
   A slot may only be reused once the command buffers that read it have
   finished; the vertex buffer sets assume at most four fields in flight
   (VertexManager::init), and the busiest object (an effect blit, one draw per
   effect layer) is used a handful of times per field, so 32 slots is several
   fields of slack.  Each slot needs its own descriptor set as well, see
   VdpPipeline::_descriptorSets. */
const size_t VdpPipeline::kUniformSlots = 32;

void VdpPipeline::setUBO(const void * ubo, int size) {
  const VkDevice device = vulkan->getDevice();
  if (MAX_UBO_SIZE < size) {
    throw std::runtime_error("MAX_UBO_SIZE over!!");
  }
  const size_t slot = (size_t)(_uniformSeq++ % kUniformSlots);
  if (_uniformBuffer == VK_NULL_HANDLE) {
    /* The slots share one allocation.  A descriptor's offset has to be a
       multiple of minUniformBufferOffsetAlignment, so the stride is at least
       that (and never below MAX_UBO_SIZE).  Mapping the whole buffer at offset
       zero keeps this independent of minMemoryMapAlignment. */
    VkPhysicalDeviceProperties props = {};
    vkGetPhysicalDeviceProperties(vulkan->getPhysicalDevice(), &props);
    VkDeviceSize align = props.limits.minUniformBufferOffsetAlignment;
    if (align < 1) align = 1;
    VkDeviceSize stride = (((VkDeviceSize)MAX_UBO_SIZE + align - 1) / align) * align;
    if (stride < (VkDeviceSize)MAX_UBO_SIZE) stride = (VkDeviceSize)MAX_UBO_SIZE;
    _uniformStride = (size_t)stride;
    vulkan->createBuffer((VkDeviceSize)_uniformStride * kUniformSlots,
      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
      _uniformBuffer, _uniformBufferMemory);
  }
  void* data;
  vkMapMemory(device, _uniformBufferMemory, 0, VK_WHOLE_SIZE, 0, &data);
  memcpy((char *)data + slot * _uniformStride, ubo, size);
  vkUnmapMemory(device, _uniformBufferMemory);
  _uniformLast = slot;
  uboSize = size;
  /* The set that belongs to this slot: updateDescriptorSets() writes this one,
     and it will not be touched again until the ring comes back around. */
  if (slot < _descriptorSets.size()) {
    _descriptorSet = _descriptorSets[slot];
  }
}


#include <array>
#include <chrono>
#include <iostream>
#include <fstream>

std::vector<char> VdpPipeline::readFile(const std::string& filename) {
  std::ifstream file(filename, std::ios::ate | std::ios::binary);

  if (!file.is_open()) {
    throw std::runtime_error("failed to open file!");
  }
  size_t fileSize = (size_t)file.tellg();
  std::vector<char> buffer(fileSize);
  file.seekg(0);
  file.read(buffer.data(), fileSize);
  file.close();
  return buffer;
}

void VdpPipeline::createGraphicsPipeline() {

  VkDevice device = vulkan->getDevice();
  /* With the shaders prebuilt, what is left of a first use is the driver's
     pipeline creation; LOG_DEBUG times it so a "why is the first field slow"
     question can be answered from a log instead of guessed. */
  const auto started = std::chrono::steady_clock::now();

  initDescriptorSets(bindid);

  if (shared != NULL && shared->built) {
    /* Someone already built this id for this render pass and polygon mode: take
       its pipeline instead of compiling and creating an identical one.  Only the
       per-object half above (uniform buffer, descriptor set) is new work. */
    _descriptorSetLayout = shared->setLayout;
    _pipelineLayout      = shared->layout;
    _graphicsPipeline    = shared->pipeline;
    return;
  }

  /* Pass independent, so the variant pipelines below share it. */
  VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
  pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  pipelineLayoutInfo.pushConstantRangeCount = 0; // Optional
  pipelineLayoutInfo.pPushConstantRanges = nullptr; // Optional
  pipelineLayoutInfo.setLayoutCount = 1;
  pipelineLayoutInfo.pSetLayouts = &_descriptorSetLayout;

  if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &_pipelineLayout) != VK_SUCCESS) {
    throw std::runtime_error("failed to create pipeline layout!");
  }

  _graphicsPipeline = buildPipeline(renderPass, VDP_WINDOW_TEST_NONE);

  if (shared != NULL) {
    /* Publish: the factory hands the same three handles to every following
       object with this id, and destroys them when it goes away. */
    shared->setLayout = _descriptorSetLayout;
    shared->layout    = _pipelineLayout;
    shared->pipeline  = _graphicsPipeline;
    shared->built     = true;
  }
  LOG_DEBUG("vkp: pipeline id %d built in %lld ms", (int)prgid,
            (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count());
}

VkPipeline VdpPipeline::getGraphicsPipeline(VkRenderPass pass, int windowTest) {
  if (pass == VK_NULL_HANDLE) pass = renderPass;
  if (windowTest == VDP_WINDOW_TEST_NONE && pass == renderPass) return _graphicsPipeline;

  const std::pair<VkRenderPass, int> key(pass, windowTest);
  std::map<std::pair<VkRenderPass, int>, VkPipeline> & variants =
      (shared != NULL) ? shared->variants : _ownVariants;
  std::map<std::pair<VkRenderPass, int>, VkPipeline>::iterator it = variants.find(key);
  if (it != variants.end()) {
    return it->second;
  }

  const VkPipeline pipeline = buildPipeline(pass, windowTest);
  variants[key] = pipeline;
  LOG_DEBUG("vkp: pipeline id %d: extra variant for render pass %p, window test %d",
            (int)prgid, (void*)pass, windowTest);
  return pipeline;
}

VkPipeline VdpPipeline::buildPipeline(VkRenderPass pass, int windowTest) {

  VkDevice device = vulkan->getDevice();
  /* createDpethStencil() reads it (the compare op is baked into the pipeline). */
  this->windowTest = windowTest;

  _vertShaderModule = compileShader(vertexShaderName, VKSC_VERTEX);
  VkPipelineShaderStageCreateInfo vertShaderStageInfo = {};
  vertShaderStageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  vertShaderStageInfo.stage = VK_SHADER_STAGE_VERTEX_BIT;
  vertShaderStageInfo.module = _vertShaderModule;
  vertShaderStageInfo.pName = "main";

  /* TEMPORARY probe (YAB_VK_FORCE_BACKFRAG=1): give the VDP2 layer pipelines
     the back screen's fragment shader (one texture fetch, no discard, no CRAM,
     no gl_FragDepth), to separate the layer shader's cost from the raster and
     write path.  The picture is wrong on purpose.

     Only the layer programs: the sprite, back and effect-blit pipelines take
     their inputs from other vertex programs, and a fragment shader that names
     different in/out locations than its vertex stage does not link (the
     pipeline then fails to create). */
  { static int on = -1;
    if (on < 0) { const char *e = getenv("YAB_VK_FORCE_BACKFRAG"); on = (e != NULL && e[0] == '1'); }
    if (on && isVdp2LayerProgram(prgid)) fragShaderName = VkShaderTexts::backFrag(); }
  _fragShaderModule = compileShader(fragShaderName, VKSC_FRAGMENT);
  VkPipelineShaderStageCreateInfo fragShaderStageInfo = {};
  fragShaderStageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  fragShaderStageInfo.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  fragShaderStageInfo.module = _fragShaderModule;
  fragShaderStageInfo.pName = "main";

  vector<VkPipelineShaderStageCreateInfo> shaderStages;
  shaderStages.push_back(vertShaderStageInfo);
  shaderStages.push_back(fragShaderStageInfo);

  VkPipelineShaderStageCreateInfo tcShaderStageInfo = {};
  if (tessControll != "") {
    tessControllModule = compileShader(tessControll, VKSC_TESS_CONTROL);
    tcShaderStageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    tcShaderStageInfo.stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
    tcShaderStageInfo.module = tessControllModule;
    tcShaderStageInfo.pName = "main";
    shaderStages.push_back(tcShaderStageInfo);
  }

  VkPipelineShaderStageCreateInfo teShaderStageInfo = {};
  if (tessEvaluation != "") {
    tessEvaluationModule = compileShader(tessEvaluation, VKSC_TESS_EVALUATION);
    teShaderStageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    teShaderStageInfo.stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
    teShaderStageInfo.module = tessEvaluationModule;
    teShaderStageInfo.pName = "main";
    shaderStages.push_back(teShaderStageInfo);
  }

  VkPipelineShaderStageCreateInfo gShaderStageInfo = {};
  if (geometry != "") {
    geometryModule = compileShader(geometry, VKSC_GEOMETRY);
    gShaderStageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    gShaderStageInfo.stage = VK_SHADER_STAGE_GEOMETRY_BIT;
    gShaderStageInfo.module = geometryModule;
    gShaderStageInfo.pName = "main";
    shaderStages.push_back(gShaderStageInfo);
  }


  VkPipelineVertexInputStateCreateInfo vertexInputInfo = {};
  vertexInputInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
  vertexInputInfo.vertexBindingDescriptionCount = 0;
  vertexInputInfo.pVertexBindingDescriptions = nullptr; // Optional
  vertexInputInfo.vertexAttributeDescriptionCount = 0;
  vertexInputInfo.pVertexAttributeDescriptions = nullptr; // Optional

  VkPipelineInputAssemblyStateCreateInfo inputAssembly = {};
  createInputAssembly(inputAssembly);

  VkRect2D render_area{};
  render_area.offset.x = 0;
  render_area.offset.y = 0;
  render_area.extent = vulkan->getSurfaceSize();

  VkViewport viewport = {};
  viewport.x = 0.0f;
  viewport.y = 0.0f;
  viewport.width = (float)render_area.extent.width;
  viewport.height = (float)render_area.extent.height;
  viewport.minDepth = 0.0f;
  viewport.maxDepth = 1.0f;

  VkRect2D scissor = {};
  scissor.offset = { 0, 0 };
  scissor.extent = render_area.extent;

  VkPipelineViewportStateCreateInfo viewportState = {};
  viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
  viewportState.viewportCount = 1;
  viewportState.pViewports = &viewport;
  viewportState.scissorCount = 1;
  viewportState.pScissors = &scissor;

  VkPipelineRasterizationStateCreateInfo rasterizer = {};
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

  VkPipelineMultisampleStateCreateInfo multisampling = {};
  multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  multisampling.sampleShadingEnable = VK_FALSE;
  multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  multisampling.minSampleShading = 1.0f; // Optional
  multisampling.pSampleMask = nullptr; // Optional
  multisampling.alphaToCoverageEnable = VK_FALSE; // Optional
  multisampling.alphaToOneEnable = VK_FALSE; // Optional
                                             // ToDo

  VkPipelineDepthStencilStateCreateInfo depthStencil = {};
  createDpethStencil(depthStencil);

  VkPipelineColorBlendAttachmentState colorBlendAttachment = {};
  createColorAttachment(colorBlendAttachment);

  /* TEMPORARY probe (YAB_VK_FORCE_NOBLEND=1): build every pipeline without
     blending, to attribute the blend path's share of the layer pass.  The
     picture is wrong on purpose. */
  { static int force_noblend = -1;
    if (force_noblend < 0) {
      const char *e = getenv("YAB_VK_FORCE_NOBLEND");
      force_noblend = (e != NULL && e[0] == '1');
    }
    if (force_noblend) colorBlendAttachment.blendEnable = VK_FALSE; }


  VkPipelineColorBlendStateCreateInfo colorBlending = {};
  createColorBlending(colorBlending, colorBlendAttachment);

  /* Local, not a member: this function runs once per render pass. */
  /* The window mask's reference value and compare mask are per layer (they come
     from the layer's WCTL bits), so they are dynamic state; only the compare op,
     which no dynamic state can change, is baked in (see VdpWindowTest). */
  const VkDynamicState dynamicStates[4] = {
    VK_DYNAMIC_STATE_VIEWPORT,
    VK_DYNAMIC_STATE_SCISSOR,
    VK_DYNAMIC_STATE_STENCIL_REFERENCE,
    VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
  };

  VkPipelineDynamicStateCreateInfo dynamicState = {};
  dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dynamicState.dynamicStateCount = 4;
  dynamicState.pDynamicStates = dynamicStates;

  auto bindingDescription = Vertex::getBindingDescription();
  auto attributeDescriptions = Vertex::getAttributeDescriptions();

  vertexInputInfo.vertexBindingDescriptionCount = 1;
  vertexInputInfo.vertexAttributeDescriptionCount = static_cast<uint32_t>(attributeDescriptions.size());
  vertexInputInfo.pVertexBindingDescriptions = &bindingDescription;
  vertexInputInfo.pVertexAttributeDescriptions = attributeDescriptions.data();

  VkPipelineTessellationStateCreateInfo tessellationState = vks::initializers::pipelineTessellationStateCreateInfo(4);

  VkGraphicsPipelineCreateInfo pipelineInfo = {};
  pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  pipelineInfo.stageCount = shaderStages.size();
  pipelineInfo.pStages = shaderStages.data();
  pipelineInfo.pVertexInputState = &vertexInputInfo;
  pipelineInfo.pInputAssemblyState = &inputAssembly;
  pipelineInfo.pViewportState = &viewportState;
  pipelineInfo.pRasterizationState = &rasterizer;
  pipelineInfo.pMultisampleState = &multisampling;
  pipelineInfo.pDepthStencilState = &depthStencil;
  pipelineInfo.pColorBlendState = &colorBlending;
  pipelineInfo.pDynamicState = &dynamicState;
  pipelineInfo.pTessellationState = &tessellationState;
  pipelineInfo.layout = _pipelineLayout;
  pipelineInfo.renderPass = pass;
  pipelineInfo.subpass = 0;
  pipelineInfo.basePipelineHandle = VK_NULL_HANDLE; // Optional
  pipelineInfo.basePipelineIndex = -1; // Optional

  VkPipeline pipeline = VK_NULL_HANDLE;
  {
    const double t0_ = VkGpuProf::nowMs();
    const VkResult pr_ = vkCreateGraphicsPipelines(device, yabVkPipelineCacheFor(device), 1, &pipelineInfo, nullptr, &pipeline);
    yab_pipe_ms += VkGpuProf::nowMs() - t0_;
    yab_pipe_n++;
    (void)pr_;
  }
  if (pipeline == VK_NULL_HANDLE) {
    throw std::runtime_error("failed to create graphics pipeline!");
  }
  return pipeline;
}

void VdpPipeline::createInputAssembly(VkPipelineInputAssemblyStateCreateInfo & inputAssembly) {
  inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
  if (tessControll != "") {
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
  }else{
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  }
  inputAssembly.primitiveRestartEnable = VK_FALSE;
}

void VdpPipeline::createColorAttachment(VkPipelineColorBlendAttachmentState & color) {

  // Defalut Blend function
  color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  color.blendEnable = VK_TRUE;
  color.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
  color.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  color.colorBlendOp = VK_BLEND_OP_ADD;
  color.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
  color.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  color.alphaBlendOp = VK_BLEND_OP_ADD;

}


// Clear regison Stencil 0
VDP1SystemClip::VDP1SystemClip(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) : VdpPipeline(vulkan, tm, vm) {

  bindid.clear();

  vertexShaderName = VkShaderTexts::vdp1SystemClipVertex();

  fragShaderName = VkShaderTexts::vdp1SystemClipFrag();

  this->prgid = PG_VDP1_SYSTEM_CLIP;


}

void VDP1SystemClip::createColorAttachment(VkPipelineColorBlendAttachmentState & color) {
  // Defalut Blend function
  color.colorWriteMask = 0;
  color.blendEnable = VK_FALSE;
}


void VDP1SystemClip::createDpethStencil(VkPipelineDepthStencilStateCreateInfo & depthStencil) {
  depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  depthStencil.depthTestEnable = VK_TRUE;
  depthStencil.depthWriteEnable = VK_TRUE;
  depthStencil.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL; // VK_COMPARE_OP_LESS;
  depthStencil.depthBoundsTestEnable = VK_FALSE;
  depthStencil.minDepthBounds = 0.0f; // Optional
  depthStencil.maxDepthBounds = 1.0f; // Optional
  depthStencil.stencilTestEnable = VK_FALSE;
  depthStencil.front = {}; // Optional
  depthStencil.stencilTestEnable = VK_TRUE;
  depthStencil.back.compareOp = VK_COMPARE_OP_ALWAYS;
  depthStencil.back.failOp = VK_STENCIL_OP_REPLACE;
  depthStencil.back.depthFailOp = VK_STENCIL_OP_REPLACE;
  depthStencil.back.passOp = VK_STENCIL_OP_REPLACE;
  depthStencil.back.compareMask = 0xff;
  depthStencil.back.writeMask = 0xff;
  depthStencil.back.reference = 1;
}


// Clear regison Stencil 1
VDP1UserClip::VDP1UserClip(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) : VDP1SystemClip(vulkan, tm, vm) {

  this->prgid = PG_VDP1_USER_CLIP;
}

void VDP1UserClip::createDpethStencil(VkPipelineDepthStencilStateCreateInfo & depthStencil) {
  depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  depthStencil.depthTestEnable = VK_TRUE;
  depthStencil.depthWriteEnable = VK_TRUE;
  depthStencil.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL; // VK_COMPARE_OP_LESS;
  depthStencil.depthBoundsTestEnable = VK_FALSE;
  depthStencil.minDepthBounds = 0.0f; // Optional
  depthStencil.maxDepthBounds = 1.0f; // Optional
  depthStencil.stencilTestEnable = VK_FALSE;
  depthStencil.front = {}; // Optional
  depthStencil.stencilTestEnable = VK_TRUE;
  depthStencil.back.compareOp = VK_COMPARE_OP_ALWAYS;
  depthStencil.back.failOp = VK_STENCIL_OP_REPLACE;
  depthStencil.back.depthFailOp = VK_STENCIL_OP_REPLACE;
  depthStencil.back.passOp = VK_STENCIL_OP_REPLACE;
  depthStencil.back.compareMask = 0xff;
  depthStencil.back.writeMask = 0xff;
  depthStencil.back.reference = 2;
}



void VdpPipeline::createDpethStencil(VkPipelineDepthStencilStateCreateInfo & depthStencil) {
  depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  depthStencil.depthTestEnable = VK_TRUE;
  depthStencil.depthWriteEnable = VK_TRUE;
  depthStencil.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL; // VK_COMPARE_OP_LESS;
  depthStencil.depthBoundsTestEnable = VK_FALSE;
  depthStencil.minDepthBounds = 0.0f; // Optional
  depthStencil.maxDepthBounds = 1.0f; // Optional

  /* The window test, the way the GLES renderer does it with glStencilFunc: the
     mask the window programs rasterised into this pass's stencil plane decides
     whether the fragment survives.  Reference and compare mask are dynamic (the
     layer's WCTL bits); a layer only reads the plane, never writes it. */
  depthStencil.stencilTestEnable =
      (windowTest != VDP_WINDOW_TEST_NONE) ? VK_TRUE : VK_FALSE;
  depthStencil.front = {}; // Optional
  depthStencil.back = {}; // Optional
  if (windowTest != VDP_WINDOW_TEST_NONE) {
    const VkCompareOp compare =
        (windowTest == VDP_WINDOW_TEST_ALL) ? VK_COMPARE_OP_EQUAL : VK_COMPARE_OP_NOT_EQUAL;
    depthStencil.front.compareOp   = compare;
    depthStencil.front.failOp      = VK_STENCIL_OP_KEEP;
    depthStencil.front.depthFailOp = VK_STENCIL_OP_KEEP;
    depthStencil.front.passOp      = VK_STENCIL_OP_KEEP;
    depthStencil.front.compareMask = 0xff;  /* dynamic */
    depthStencil.front.writeMask   = 0x00;
    depthStencil.front.reference   = 0;     /* dynamic */
    depthStencil.back = depthStencil.front;
  }

  /* TEMPORARY probe (YAB_VK_NO_DEPTHSTATE=1): drop the depth test and write for
     the VDP2 pipelines, to attribute the depth read-modify-write cost.  The
     picture is wrong on purpose (the priority ladder is gone). */
  { static int on = -1;
    if (on < 0) { const char *e = getenv("YAB_VK_NO_DEPTHSTATE"); on = (e != NULL && e[0] == '1'); }
#ifdef YAB_VK_NO_DEPTHSTATE_BUILD
    on = 1;   /* build-time form: an Android app cannot set the variable */
#endif
    if (on) { depthStencil.depthTestEnable = VK_FALSE; depthStencil.depthWriteEnable = VK_FALSE; } }
}

void VdpPipeline::createColorBlending(VkPipelineColorBlendStateCreateInfo & colorBlending, VkPipelineColorBlendAttachmentState & colorAttachment) {
  colorBlending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  colorBlending.logicOpEnable = VK_FALSE;
  colorBlending.logicOp = VK_LOGIC_OP_COPY; // Optional
  colorBlending.attachmentCount = 1;
  colorBlending.pAttachments = &colorAttachment;
  colorBlending.blendConstants[0] = 0.0f; // Optional
  colorBlending.blendConstants[1] = 0.0f; // Optional
  colorBlending.blendConstants[2] = 0.0f; // Optional
  colorBlending.blendConstants[3] = 0.0f; // Optional
}

VdpPipelineDst::VdpPipelineDst(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) : VdpPipeline(vulkan, tm, vm) {
  prgid = PG_NORMAL_DSTALPHA;
}

void VdpPipelineDst::createColorAttachment(VkPipelineColorBlendAttachmentState & color) {
  // Defalut Blend function
  color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  color.blendEnable = VK_TRUE;
  color.srcColorBlendFactor = VK_BLEND_FACTOR_DST_ALPHA;
  color.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
  color.colorBlendOp = VK_BLEND_OP_ADD;
  color.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  color.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
  color.alphaBlendOp = VK_BLEND_OP_ADD;
}



VdpPipelineAdd::VdpPipelineAdd(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) : VdpPipeline(vulkan, tm, vm) {
  prgid = PG_VDP2_ADDBLEND;
}

void VdpPipelineAdd::createColorAttachment(VkPipelineColorBlendAttachmentState & color) {
  // Defalut Blend function
  color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  color.blendEnable = VK_TRUE;
  color.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
  color.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
  color.colorBlendOp = VK_BLEND_OP_ADD;
  color.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  color.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
  color.alphaBlendOp = VK_BLEND_OP_ADD;
}

VdpPipelineNoblend::VdpPipelineNoblend(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) : VdpPipeline(vulkan, tm, vm) {
  prgid = PG_VDP2_NOBLEND;
}

void VdpPipelineNoblend::createColorAttachment(VkPipelineColorBlendAttachmentState & color) {
  // Defalut Blend function
  color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  color.blendEnable = VK_FALSE;
  color.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
  color.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
  color.colorBlendOp = VK_BLEND_OP_ADD;
  color.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  color.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
  color.alphaBlendOp = VK_BLEND_OP_ADD;
}


VdpLineBase::VdpLineBase(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) : VdpPipeline(vulkan, tm, vm) {

  bindid.clear();
  bindid.push_back(bindIdTexture);
  bindid.push_back(bindIdColorRam);
  bindid.push_back(bindIdLine);

  fragShaderName = VkShaderTexts::lineBaseFrag();

}

VdpLineCol::VdpLineCol(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) : VdpLineBase(vulkan, tm, vm) {
  fragShaderName = VkShaderTexts::lineColFrag();
  prgid = PG_LINECOLOR_INSERT;
}

VdpCramLine::VdpCramLine(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) : VdpLineBase(vulkan, tm, vm) {
  fragShaderName = VkShaderTexts::cramLineFrag();
  prgid = PG_LINECOLOR_INSERT_CRAM;
}


void VdpPipeline::initDescriptorSets(const vector<int> & bindid) {

  VkDevice device = vulkan->getDevice();

  vector<VkDescriptorSetLayoutBinding> layoutBindings;

  // _descriptorSetLayout 
  VkDescriptorSetLayoutBinding uboLayoutBinding = {};
  uboLayoutBinding.binding = 0;
  uboLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
  uboLayoutBinding.descriptorCount = 1;
  uboLayoutBinding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
  if (tessControll != "") uboLayoutBinding.stageFlags |= VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
  if (tessEvaluation != "") uboLayoutBinding.stageFlags |= VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
  if (geometry != "") uboLayoutBinding.stageFlags |= VK_SHADER_STAGE_GEOMETRY_BIT;
  uboLayoutBinding.pImmutableSamplers = nullptr; // Optional

  layoutBindings.push_back(uboLayoutBinding);

  for (int i = 0; i < bindid.size(); i++) {
    VkDescriptorSetLayoutBinding sampler = {};
    sampler.binding = bindid[i];
    sampler.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    sampler.descriptorCount = 1;
    sampler.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    sampler.pImmutableSamplers = nullptr;
    layoutBindings.push_back(sampler);
  }

  VkDescriptorSetLayoutCreateInfo layoutInfo = {};
  layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  layoutInfo.bindingCount = static_cast<uint32_t>(layoutBindings.size());
  layoutInfo.pBindings = layoutBindings.data();

  if (shared != NULL && shared->setLayout != VK_NULL_HANDLE) {
    /* Same id, so the same bindings: reuse the layout the first object built.
       The set itself is still per object -- it points at this object's uniform
       buffer. */
    _descriptorSetLayout = shared->setLayout;
  }
  else if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &_descriptorSetLayout) != VK_SUCCESS) {
    throw std::runtime_error("failed to create descriptor set layout!");
  }
  else if (shared != NULL) {
    shared->setLayout = _descriptorSetLayout;
  }

  vector<VkDescriptorPoolSize> poolSizes;

  VkDescriptorPoolSize uni;
  uni.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
  uni.descriptorCount = (uint32_t)kUniformSlots;
  poolSizes.push_back(uni);

  for (int i = 0; i < bindid.size(); i++) {
    VkDescriptorPoolSize pool = {};
    pool.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    pool.descriptorCount = (uint32_t)kUniformSlots;
    poolSizes.push_back(pool);
  }

  VkDescriptorPoolCreateInfo poolInfo = {};
  poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
  poolInfo.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
  poolInfo.pPoolSizes = poolSizes.data();
  poolInfo.maxSets = (uint32_t)kUniformSlots;

  if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &_descriptorPool) != VK_SUCCESS) {
    throw std::runtime_error("failed to create descriptor pool!");
  }

  /* One set per ring slot; see _descriptorSets and setUBO(). */
  std::vector<VkDescriptorSetLayout> layouts(kUniformSlots, _descriptorSetLayout);
  VkDescriptorSetAllocateInfo allocInfo = {};
  allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
  allocInfo.descriptorPool = _descriptorPool;
  allocInfo.descriptorSetCount = (uint32_t)kUniformSlots;
  allocInfo.pSetLayouts = layouts.data();
  _descriptorSets.resize(kUniformSlots);
  if (vkAllocateDescriptorSets(device, &allocInfo, _descriptorSets.data()) != VK_SUCCESS) {
    throw std::runtime_error("failed to allocate descriptor set!");
  }
  _descriptorSet = _descriptorSets[0];

}

void VdpPipeline::updateDescriptorSets()
{

  VkDevice device = vulkan->getDevice();

  std::vector<VkWriteDescriptorSet> descriptorWrites;


  VkDescriptorBufferInfo bufferInfo = {};
  bufferInfo.buffer = _uniformBuffer;
  bufferInfo.offset = (VkDeviceSize)(_uniformLast * _uniformStride);
  bufferInfo.range = uboSize;

  VkWriteDescriptorSet descriptorWrite = {};
  descriptorWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
  descriptorWrite.dstSet = _descriptorSet;
  descriptorWrite.dstBinding = 0;
  descriptorWrite.dstArrayElement = 0;
  descriptorWrite.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
  descriptorWrite.descriptorCount = 1;
  descriptorWrite.pBufferInfo = &bufferInfo;
  descriptorWrites.push_back(descriptorWrite);

  VkDescriptorImageInfo imageInfos[32];
  for (int i = 0; i < bindid.size(); i++) {

    imageInfos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    imageInfos[i].imageView = samplers[bindid[i]].img;
    imageInfos[i].sampler = samplers[bindid[i]].smp;

    VkWriteDescriptorSet descriptorWrite = {};
    descriptorWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    descriptorWrite.dstSet = _descriptorSet;
    descriptorWrite.dstBinding = bindid[i];
    descriptorWrite.dstArrayElement = 0;
    descriptorWrite.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    descriptorWrite.descriptorCount = 1;
    descriptorWrite.pImageInfo = &imageInfos[i];
    descriptorWrites.push_back(descriptorWrite);
  }

  vkUpdateDescriptorSets(device, static_cast<uint32_t>(descriptorWrites.size()), descriptorWrites.data(), 0, nullptr);

}

VdpPipelineMosaic::VdpPipelineMosaic(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm,
                                     BlitBlend blend) : VdpPipelineBlit(vulkan, tm, vm, blend) {
  bindid.clear();
  bindid.push_back(bindIdTexture);

  fragShaderName = VkShaderTexts::mosaicFrag();

  prgid = PG_VDP2_MOSAIC;

}

VdpPipelinePerLine::VdpPipelinePerLine(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm,
                                       BlitBlend blend) : VdpPipelineBlit(vulkan, tm, vm, blend) {
  bindid.clear();
  bindid.push_back(bindIdTexture);
  bindid.push_back(bindIdLine);

  fragShaderName = VkShaderTexts::perLineFrag();

  prgid = PG_VDP2_PER_LINE_ALPHA;

}

VdpPipelineSpecialPriorityColorOffset::VdpPipelineSpecialPriorityColorOffset(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) : VdpPipeline(vulkan, tm, vm) {
  bindid.clear();
  bindid.push_back(bindIdTexture);
  bindid.push_back(bindIdLine);
  bindid.push_back(bindIdColorRam);

  fragShaderName = VkShaderTexts::specialPriorityColorOffsetFrag();

  prgid = PG_VDP2_NORMAL_CRAM_SPECIAL_PRIORITY_COLOROFFSET;
}

VdpPipelinePerLineDst::VdpPipelinePerLineDst(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) : VdpPipelinePerLine(vulkan, tm, vm) {
  prgid = PG_VDP2_PER_LINE_ALPHA_DST;
}

VdpPipelineBlur::VdpPipelineBlur(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm,
                                 BlitBlend blend) : VdpPipelineBlit(vulkan, tm, vm, blend) {
  bindid.clear();
  bindid.push_back(bindIdTexture);

  fragShaderName = VkShaderTexts::blurFrag();

  prgid = PG_VDP2_BLUR;
}

void VdpPipelinePerLineDst::createColorAttachment(VkPipelineColorBlendAttachmentState & color) {
  color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  color.blendEnable = VK_TRUE;
  color.srcColorBlendFactor = VK_BLEND_FACTOR_DST_ALPHA;
  color.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
  color.colorBlendOp = VK_BLEND_OP_ADD;
  color.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  color.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
  color.alphaBlendOp = VK_BLEND_OP_ADD;
}

VdpBack::VdpBack(
  VIDVulkan * vulkan,
  TextureManager * tm,
  VertexManager * vm
) : VdpPipeline(vulkan, tm, vm) {

  bindid.clear();
  bindid.push_back(bindIdTexture);

  fragShaderName = VkShaderTexts::backFrag();

  this->prgid = PG_VDP2_BACK;
}

void VdpBack::createDpethStencil(VkPipelineDepthStencilStateCreateInfo & depthStencil) {
  VdpPipeline::createDpethStencil(depthStencil);
  depthStencil.depthTestEnable = VK_FALSE;
  depthStencil.depthWriteEnable = VK_FALSE;
}

void VdpBack::createColorAttachment(VkPipelineColorBlendAttachmentState & color) {
  color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  color.blendEnable = VK_FALSE;
  color.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
  color.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
  color.colorBlendOp = VK_BLEND_OP_ADD;
  color.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  color.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
  color.alphaBlendOp = VK_BLEND_OP_ADD;
}


VdpPipelineCram::VdpPipelineCram(
  VIDVulkan * vulkan,
  TextureManager * tm,
  VertexManager * vm
) : VdpPipeline(vulkan, tm, vm) {

  bindid.clear();
  bindid.push_back(bindIdTexture);
  bindid.push_back(bindIdLine);
  bindid.push_back(bindIdColorRam);

  fragShaderName = VkShaderTexts::cramFrag();

  prgid = PG_VDP2_NORMAL_CRAM;
}


VdpPipelineCramNoblend::VdpPipelineCramNoblend(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) : VdpPipelineCram(vulkan, tm, vm) {
  prgid = PG_VDP2_NOBLEND_CRAM;
}

void VdpPipelineCramNoblend::createColorAttachment(VkPipelineColorBlendAttachmentState & color) {
  // Defalut Blend function
  color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  color.blendEnable = VK_FALSE;
  color.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
  color.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
  color.colorBlendOp = VK_BLEND_OP_ADD;
  color.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  color.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
  color.alphaBlendOp = VK_BLEND_OP_ADD;
}

VdpPipelineCramSpecialPriority::VdpPipelineCramSpecialPriority(
  VIDVulkan * vulkan,
  TextureManager * tm,
  VertexManager * vm
) : VdpPipeline(vulkan, tm, vm) {
  bindid.clear();
  bindid.push_back(bindIdTexture);
  bindid.push_back(bindIdColorRam);

  fragShaderName = VkShaderTexts::cramSpecialPriorityFrag();
  prgid = PG_VDP2_CRAM_SPECIAL_PRIORITY;
}


VdpPipelineCramAdd::VdpPipelineCramAdd(
  VIDVulkan * vulkan,
  TextureManager * tm,
  VertexManager * vm
) : VdpPipelineCram(vulkan, tm, vm) {

  bindid.clear();
  bindid.push_back(bindIdTexture);
  bindid.push_back(bindIdColorRam);

  fragShaderName = VkShaderTexts::cramAddFrag();

  prgid = PG_VDP2_ADDCOLOR_CRAM;
}

void VdpPipelineCramAdd::createColorAttachment(VkPipelineColorBlendAttachmentState & color) {
  // Defalut Blend function
  color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  color.blendEnable = VK_TRUE;
  color.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
  color.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
  color.colorBlendOp = VK_BLEND_OP_ADD;
  color.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  color.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
  color.alphaBlendOp = VK_BLEND_OP_ADD;
}


VdpPipelineCramDst::VdpPipelineCramDst(
  VIDVulkan * vulkan,
  TextureManager * tm,
  VertexManager * vm
) : VdpPipelineCram(vulkan, tm, vm) {

  /* Destination-alpha blending is the one layer kind that keeps the per-fragment depth write in the GLES renderer too. */
  fragShaderName = VkShaderTexts::cramDepthFrag();
  prgid = PG_VDP2_NORMAL_CRAM_DSTALPHA;
}

void VdpPipelineCramDst::createColorAttachment(VkPipelineColorBlendAttachmentState & color) {
  // Defalut Blend function
  color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  color.blendEnable = VK_TRUE;
  color.srcColorBlendFactor = VK_BLEND_FACTOR_DST_ALPHA;
  color.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
  color.colorBlendOp = VK_BLEND_OP_ADD;
  color.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  color.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
  color.alphaBlendOp = VK_BLEND_OP_ADD;
}


void VdpPipelineBlit::createColorAttachment(VkPipelineColorBlendAttachmentState & color) {
  VdpPipeline::createColorAttachment(color);
  switch (blend) {
  case BLIT_BLEND_NONE: color.blendEnable = VK_FALSE; break;
  case BLIT_BLEND_DST:
    color.srcColorBlendFactor = VK_BLEND_FACTOR_DST_ALPHA;
    color.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    color.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    color.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    break;
  case BLIT_BLEND_ADD_SRC:
    color.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    color.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    break;
  case BLIT_BLEND_ADD_ONE:
    color.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    color.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
    break;
  default: break;
  }
}

VdpPipelineBlit::VdpPipelineBlit(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm,
                                 BlitBlend blend) : VdpPipeline(vulkan, tm, vm), blend(blend) {
  bindid.clear();
  bindid.push_back(bindIdTexture);

  vertexShaderName = VkShaderTexts::blitVertex();


  fragShaderName = VkShaderTexts::blitFrag();

  prgid = PG_VULKAN_BLIT;

}


VdpPipelineWindow::VdpPipelineWindow(int id, VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) : VdpPipeline(vulkan, tm, vm) {

  this->id = id;

  bindid.clear();

  vertexShaderName = VkShaderTexts::windowVertex();


  fragShaderName = VkShaderTexts::windowFrag();

  prgid = PG_VULKAN_WINDOW;
}


void VdpPipelineWindow::createColorBlending(VkPipelineColorBlendStateCreateInfo & colorBlending, VkPipelineColorBlendAttachmentState & colorAttachment) {
  colorBlending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  colorBlending.logicOpEnable = VK_FALSE;
  colorBlending.logicOp = VK_LOGIC_OP_COPY; // Optional

  colorBlending.attachmentCount = 1;
  colorBlending.pAttachments = &colorAttachment;
  colorBlending.blendConstants[0] = 0.0f;
  colorBlending.blendConstants[1] = 0.0f;
  colorBlending.blendConstants[2] = 0.0f;
  colorBlending.blendConstants[3] = 0.0f;
}


void VdpPipelineWindow::createInputAssembly(VkPipelineInputAssemblyStateCreateInfo & inputAssembly) {
  inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
  inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
  inputAssembly.primitiveRestartEnable = VK_FALSE;
}


void VdpPipelineWindow::createColorAttachment(VkPipelineColorBlendAttachmentState & color) {
  /* The mask program writes the stencil plane only; the colour attachment is
     untouched, and blending it in would be a read-modify-write of a tile for
     nothing. */
  color.colorWriteMask = 0;
  color.blendEnable = VK_FALSE;
}

void VdpPipelineWindow::createDpethStencil(VkPipelineDepthStencilStateCreateInfo & depthStencil) {
  depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  /* No depth: this draw only marks which pixels the window contains, and the
     layers' priority staircase is the depth plane's only writer. */
  depthStencil.depthTestEnable = VK_FALSE;
  depthStencil.depthWriteEnable = VK_FALSE;
  depthStencil.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL; // VK_COMPARE_OP_LESS;
  depthStencil.depthBoundsTestEnable = VK_FALSE;
  depthStencil.minDepthBounds = 0.0f; // Optional
  depthStencil.maxDepthBounds = 1.0f; // Optional

  /* Replace this window's own stencil bit wherever its geometry covers, leaving
     the other window's bit (and the rest of the plane) alone.  The value is
     static because there is one of these pipelines per window (id 0 and 1). */
  depthStencil.stencilTestEnable = VK_TRUE;
  depthStencil.front.compareOp   = VK_COMPARE_OP_ALWAYS;
  depthStencil.front.failOp      = VK_STENCIL_OP_KEEP;
  depthStencil.front.depthFailOp = VK_STENCIL_OP_KEEP;
  depthStencil.front.passOp      = VK_STENCIL_OP_REPLACE;
  depthStencil.front.compareMask = 0xff;
  depthStencil.front.writeMask   = (uint32_t)1 << id;
  depthStencil.front.reference   = (uint32_t)1 << id;
  depthStencil.back = depthStencil.front;
}


int Vdp1GroundShading::polygonMode = PERSPECTIVE_CORRECTION;

void Vdp1GroundShading::createColorAttachment(VkPipelineColorBlendAttachmentState & color) {
  color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  color.blendEnable = VK_FALSE;
}

void Vdp1GroundShading::createDpethStencil(VkPipelineDepthStencilStateCreateInfo & depthStencil) {

  depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  depthStencil.depthTestEnable = VK_FALSE;
  depthStencil.depthWriteEnable = VK_FALSE;
  depthStencil.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL; // VK_COMPARE_OP_LESS;
  depthStencil.depthBoundsTestEnable = VK_FALSE;
  depthStencil.minDepthBounds = 0.0f; // Optional
  depthStencil.maxDepthBounds = 1.0f; // Optional
  /* Stencil carries the user clip mask, and only a sprite that has a user clip
     reads it.  A field without one runs its pass colour-only (no stencil
     attachment, system clip as a scissor), so those pipelines must not declare
     a stencil test the pass cannot satisfy. */
  depthStencil.stencilTestEnable = (clipmode != 0) ? VK_TRUE : VK_FALSE;

  switch (clipmode) {
  case 0: // nodrmal
    depthStencil.back.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    depthStencil.back.failOp = VK_STENCIL_OP_KEEP;
    depthStencil.back.depthFailOp = VK_STENCIL_OP_KEEP;
    depthStencil.back.passOp = VK_STENCIL_OP_KEEP;
    depthStencil.back.compareMask = 0xff;
    depthStencil.back.writeMask = 0xff;
    depthStencil.back.reference = 1;
    depthStencil.front.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    depthStencil.front.failOp = VK_STENCIL_OP_KEEP;
    depthStencil.front.depthFailOp = VK_STENCIL_OP_KEEP;
    depthStencil.front.passOp = VK_STENCIL_OP_KEEP;
    depthStencil.front.compareMask = 0xff;
    depthStencil.front.writeMask = 0xff;
    depthStencil.front.reference = 1;
    break;
  case 1: // inside
    depthStencil.back.compareOp = VK_COMPARE_OP_EQUAL;
    depthStencil.back.failOp = VK_STENCIL_OP_KEEP;
    depthStencil.back.depthFailOp = VK_STENCIL_OP_KEEP;
    depthStencil.back.passOp = VK_STENCIL_OP_KEEP;
    depthStencil.back.compareMask = 0xff;
    depthStencil.back.writeMask = 0xff;
    depthStencil.back.reference = 2;
    depthStencil.front.compareOp = VK_COMPARE_OP_EQUAL;
    depthStencil.front.failOp = VK_STENCIL_OP_KEEP;
    depthStencil.front.depthFailOp = VK_STENCIL_OP_KEEP;
    depthStencil.front.passOp = VK_STENCIL_OP_KEEP;
    depthStencil.front.compareMask = 0xff;
    depthStencil.front.writeMask = 0xff;
    depthStencil.front.reference = 2;
    break;
  case 2: // outside
    depthStencil.back.compareOp = VK_COMPARE_OP_EQUAL;
    depthStencil.back.failOp = VK_STENCIL_OP_KEEP;
    depthStencil.back.depthFailOp = VK_STENCIL_OP_KEEP;
    depthStencil.back.passOp = VK_STENCIL_OP_KEEP;
    depthStencil.back.compareMask = 0xff;
    depthStencil.back.writeMask = 0xff;
    depthStencil.back.reference = 1;
    depthStencil.front.compareOp = VK_COMPARE_OP_EQUAL;
    depthStencil.front.failOp = VK_STENCIL_OP_KEEP;
    depthStencil.front.depthFailOp = VK_STENCIL_OP_KEEP;
    depthStencil.front.passOp = VK_STENCIL_OP_KEEP;
    depthStencil.front.compareMask = 0xff;
    depthStencil.front.writeMask = 0xff;
    depthStencil.front.reference = 1;
    break;

  }
}

Vdp1GroundShadingClipInside::Vdp1GroundShadingClipInside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : Vdp1GroundShading(vulkan, tm, vm) {
  prgid = PG_VFP1_GOURAUDSAHDING_CLIP_INSIDE;
  clipmode = 1;
}

Vdp1GroundShadingClipOutside::Vdp1GroundShadingClipOutside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : Vdp1GroundShading(vulkan, tm, vm) {
  prgid = PG_VFP1_GOURAUDSAHDING_CLIP_OUTSIDE;
  clipmode = 2;
}


Vdp1GroundShading::Vdp1GroundShading(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : VdpPipeline(vulkan, tm, vm) {

  /* The patch/tessellation shaders expect one four-point patch per quad, and the
     only data path that builds one is genPolygon()'s GPU_TESSERATION branch.  The
     core's option values name the other three modes differently, so selecting the
     patch pipeline for them fed it triangle data -- which is what stretched the
     geometry whenever the option was not "perspective_correction_tess".  Align the
     shader with the data path: GPU_TESSERATION takes the patch pipeline, every
     other mode the plain one.  (The distortion-driven subdivision the GLES path
     implements for perspective_correction_tess is still missing here.) */
  if (Vdp1GroundShading::polygonMode != GPU_TESSERATION) {
      vertexShaderName = VkShaderTexts::groundVertexPlain();

  }
  else /* polygonMode == GPU_TESSERATION */ {
    vertexShaderName = VkShaderTexts::groundVertexTess();

    tessControll = VkShaderTexts::groundTessControl();

    tessEvaluation = VkShaderTexts::groundTessEvaluation();

    geometry = VkShaderTexts::groundGeometry();

  }

  bindid.clear();
  bindid.push_back(bindIdTexture);

  fragShaderName = VkShaderTexts::groundFrag();
  prgid = PG_VFP1_GOURAUDSAHDING;
  clipmode = 0;
}

Vdp1GroundShadingTess::Vdp1GroundShadingTess(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : Vdp1GroundShading(vulkan, tm, vm) {



}

Vdp1GroundShadingSpd::Vdp1GroundShadingSpd(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : Vdp1GroundShading(vulkan, tm, vm) {

  bindid.clear();
  bindid.push_back(bindIdTexture);

  fragShaderName = VkShaderTexts::groundSpdFrag();
  prgid = PG_VFP1_GOURAUDSAHDING_SPD;
}

Vdp1GroundShadingSpdClipInside::Vdp1GroundShadingSpdClipInside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : Vdp1GroundShadingSpd(vulkan, tm, vm)
{
  prgid = PG_VFP1_GOURAUDSAHDING_SPD_CLIP_INSIDE;
  this->clipmode = 1;
}

Vdp1GroundShadingSpdClipOutside::Vdp1GroundShadingSpdClipOutside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : Vdp1GroundShadingSpd(vulkan, tm, vm)
{
  prgid = PG_VFP1_GOURAUDSAHDING_SPD_CLIP_OUTSIDE;
  this->clipmode = 2;
}

VDP1Mesh::VDP1Mesh(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) : Vdp1GroundShading(vulkan, tm, vm) {

  bindid.clear();
  bindid.push_back(bindIdTexture);

  fragShaderName = VkShaderTexts::meshFrag();

  prgid = PG_VFP1_MESH;
}

VDP1MeshClipInside::VDP1MeshClipInside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : VDP1Mesh(vulkan, tm, vm)
{
  prgid = PG_VFP1_MESH_CLIP_INSIDE;
  this->clipmode = 1;
}

VDP1MeshClipOutside::VDP1MeshClipOutside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : VDP1Mesh(vulkan, tm, vm)
{
  prgid = PG_VFP1_MESH_CLIP_OUTSIDE;
  this->clipmode = 2;
}

VDP1HalfLuminance::VDP1HalfLuminance(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) :
  Vdp1GroundShading(vulkan, tm, vm) {

  bindid.clear();
  bindid.push_back(bindIdTexture);
  bindid.push_back(bindIdFbo);


  fragShaderName = VkShaderTexts::halfLuminanceFrag();

  prgid = PG_VFP1_HALF_LUMINANCE;
}

VDP1HalfLuminanceClipInside::VDP1HalfLuminanceClipInside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : VDP1HalfLuminance(vulkan, tm, vm)
{
  prgid = PG_VFP1_HALF_LUMINANCE_INSIDE;
  this->clipmode = 1;
}

VDP1HalfLuminanceClipOutside::VDP1HalfLuminanceClipOutside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : VDP1HalfLuminance(vulkan, tm, vm)
{
  prgid = PG_VFP1_HALF_LUMINANCE_OUTSIDE;
  this->clipmode = 2;
}

VDP1Shadow::VDP1Shadow(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm) :
  VDP1GlowShadingAndHalfTransOperation(vulkan, tm, vm) {

  bindid.clear();
  bindid.push_back(bindIdTexture);
  bindid.push_back(bindIdFbo);

  fragShaderName = VkShaderTexts::shadowFrag();

  prgid = PG_VFP1_SHADOW;
}

VDP1ShadowClipInside::VDP1ShadowClipInside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : VDP1Shadow(vulkan, tm, vm)
{
  prgid = PG_VFP1_SHADOW_CLIP_INSIDE;
  this->clipmode = 1;
}

VDP1ShadowClipOutsize::VDP1ShadowClipOutsize(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : VDP1Shadow(vulkan, tm, vm)
{
  prgid = PG_VFP1_SHADOW_CLIP_OUTSIDE;
  this->clipmode = 2;
}

VDP1GlowShadingAndHalfTransOperation::VDP1GlowShadingAndHalfTransOperation(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : Vdp1GroundShading(vulkan, tm, vm) {

  bindid.clear();
  bindid.push_back(bindIdTexture);
  bindid.push_back(bindIdFbo);

  fragShaderName = VkShaderTexts::glowFrag();
  prgid = PG_VFP1_GOURAUDSAHDING_HALFTRANS;
  needBarrier = true;

}

VDP1GlowShadingAndHalfTransOperationClipInside::VDP1GlowShadingAndHalfTransOperationClipInside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : VDP1GlowShadingAndHalfTransOperation(vulkan, tm, vm)
{
  prgid = PG_VFP1_GOURAUDSAHDING_HALFTRANS_CLIP_INSIDE;
  this->clipmode = 1;
}

VDP1GlowShadingAndHalfTransOperationClipOutside::VDP1GlowShadingAndHalfTransOperationClipOutside(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : VDP1GlowShadingAndHalfTransOperation(vulkan, tm, vm)
{
  prgid = PG_VFP1_GOURAUDSAHDING_HALFTRANS_CLIP_OUTSIDE;
  this->clipmode = 2;
}


VdpRbgCramLinePipeline::VdpRbgCramLinePipeline(VIDVulkan * vulkan, TextureManager * tm, VertexManager * vm)
  : VdpPipeline(vulkan, tm, vm) {

  bindid.clear();
  bindid.push_back(bindIdTexture);
  bindid.push_back(bindIdColorRam);
  bindid.push_back(bindIdLine);

  prgid = PG_VDP2_RBG_CRAM_LINE;

  fragShaderName = VkShaderTexts::rbgCramLineFrag();

}

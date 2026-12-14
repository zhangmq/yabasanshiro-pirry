/* -----------------------------------------------------
This source code is public domain ( CC0 )
The code is provided as-is without limitations, requirements and responsibilities.
Creators and contributors to this source code are provided as a token of appreciation
and no one associated with this source code can be held responsible for any possible
damages or losses of any kind.

Original file creator:  Niko Kauppi (Code maintenance)
Contributors:
----------------------------------------------------- */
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

#include "BUILD_OPTIONS.h"
#include "Platform.h"

#include "Renderer.h"
#include "Shared.h"
#include "Window.h"

#include <cstdlib>
#include <assert.h>
#include <vector>
#include <iostream>
#include <sstream>

#include "VulkanTools.h"
#include "../libretro/log.h"
#include "../libretro/log.h"

#ifdef __LIBRETRO__
/* The front end creates the instance and the device (retro_hw_render_interface
   _vulkan) and the core must use them as they are: a libretro core cannot bring
   its own loader, and a second instance would not share the device the front
   end hands to set_image.  Window_libretro.cpp owns those handles. */
extern "C" VkInstance yabLibretroVkInstance(void);
extern "C" VkPhysicalDevice yabLibretroVkGpu(void);
extern "C" VkDevice yabLibretroVkDeviceHandle(void);
extern "C" VkQueue yabLibretroVkQueueHandle(void);
extern "C" uint32_t yabLibretroVkQueueIndex(void);
#endif


/* ---- the driver pipeline cache ----------------------------------------- */

static VkPipelineCache g_pipeline_cache = VK_NULL_HANDLE;
static char            g_cache_path[512];
static const char *  (*g_cache_path_provider)(void);

/* The path is asked for at the first pipeline creation, not at attach time: the
   front end's save directory is resolved during content load, which happens
   after the renderer object exists but before the first pipeline. */
void yabVkPipelineCacheSetPathProvider(const char *(*provider)(void))
{
  g_cache_path_provider = provider;
}

/* Create the cache from the blob the last launch left, if there is one.  The
   blob is opaque: a stale or foreign one is accepted and ignored entry by
   entry, so the only cost of a bad file is the read. */
VkPipelineCache yabVkPipelineCacheFor(VkDevice device)
{
  void *data = NULL;
  size_t size = 0;
  VkPipelineCacheCreateInfo info;

  if (g_pipeline_cache != VK_NULL_HANDLE)
    return g_pipeline_cache;
  if (g_cache_path_provider != NULL) {
    const char *path = g_cache_path_provider();
    if (path != NULL)
      snprintf(g_cache_path, sizeof(g_cache_path), "%s", path);
  }
  if (g_cache_path[0] != '\0') {
    FILE *f = fopen(g_cache_path, "rb");
    if (f != NULL) {
      size_t got;
      fseek(f, 0, SEEK_END);
      size = (size_t)ftell(f);
      fseek(f, 0, SEEK_SET);
      if (size > 0 && size < (16u << 20)) {
        data = malloc(size);
        if (data != NULL) {
          got = fread(data, 1, size, f);
          if (got != size) {
            free(data);
            data = NULL;
            size = 0;
          }
        }
      } else {
        size = 0;
      }
      fclose(f);
    }
  }

  memset(&info, 0, sizeof(info));
  info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
  info.initialDataSize = size;
  info.pInitialData = data;
  if (vkCreatePipelineCache(device, &info, NULL, &g_pipeline_cache) != VK_SUCCESS) {
    info.initialDataSize = 0;
    info.pInitialData = NULL;
    if (vkCreatePipelineCache(device, &info, NULL, &g_pipeline_cache) != VK_SUCCESS)
      g_pipeline_cache = VK_NULL_HANDLE;
  }
  LOG_INFO("vkr: pipeline cache %s (%u bytes)", data != NULL ? "loaded" : "empty",
           (unsigned)size);
  free(data);
  return g_pipeline_cache;
}

/* Write the cache back.  Written beside the target and renamed, so a crash
   mid-write cannot leave a half blob behind. */
void yabVkPipelineCacheSave(VkDevice device)
{
  char tmp[sizeof(g_cache_path) + 8];
  size_t size = 0;
  VkResult res;

  if (device == VK_NULL_HANDLE || g_pipeline_cache == VK_NULL_HANDLE || g_cache_path[0] == '\0')
    return;
  if (vkGetPipelineCacheData(device, g_pipeline_cache, &size, NULL) != VK_SUCCESS || size == 0)
    return;
  {
    std::vector<char> blob(size);
    size_t got = size;
    FILE *f;
    res = vkGetPipelineCacheData(device, g_pipeline_cache, &got, blob.data());
    if (res != VK_SUCCESS && res != VK_INCOMPLETE)
      return;
    snprintf(tmp, sizeof(tmp), "%s.new", g_cache_path);
    f = fopen(tmp, "wb");
    if (f == NULL)
      return;
    if (fwrite(blob.data(), 1, got, f) != got) {
      fclose(f);
      remove(tmp);
      return;
    }
    fclose(f);
    if (rename(tmp, g_cache_path) != 0)
      remove(tmp);
    else
      LOG_INFO("vkr: pipeline cache saved (%u bytes)", (unsigned)got);
  }
}

Renderer::Renderer()
{
#ifdef __LIBRETRO__
  _instance = yabLibretroVkInstance();
  _gpu      = yabLibretroVkGpu();
  _device   = yabLibretroVkDeviceHandle();
  _queue    = yabLibretroVkQueueHandle();
  _queueCompute = _queue;
  _graphics_family_index = yabLibretroVkQueueIndex();
  _compute_family_index  = _graphics_family_index;
  vkGetPhysicalDeviceProperties(_gpu, &_gpu_properties);
  vkGetPhysicalDeviceMemoryProperties(_gpu, &_gpu_memory_properties);
  return;
#else
  LOGI("InitPlatform in");
  InitPlatform();
  LOGI("InitPlatform out");
  _SetupLayersAndExtensions();
#if 0 //_DEBUG
  _SetupDebug();
#endif
  LOGI("_InitInstance in");
  _InitInstance();
  LOGI("_InitInstance out");
#if 0 //_DEBUG
  _InitDebug();
#endif
  LOGI("_InitDevice in");
  _InitDevice();
  LOGI("_InitDevice out");
#endif /* __LIBRETRO__ */
}

Renderer::~Renderer()
{
  delete _window;
#ifdef __LIBRETRO__
  /* The device and the instance belong to the front end. */
  return;
#endif
  _DeInitDevice();
#if 0 //_DEBUG
  _DeInitDebug();
#endif
  _DeInitInstance();
  DeInitPlatform();
}

void Renderer::setNativeWindow(void * nativeWindow) {
  if (_window == NULL) {
#if defined(ANDROID)
    LOGI("%s", "setNativeWindow first");
#endif
    OpenWindow(800, 600, "Yaba sanshiro Vulkan", nativeWindow);
  }
  else {
#if defined(ANDROID)
    LOGI("%s", "setNativeWindow 2");
#endif
    _window->setNativeWindow(nativeWindow);
  }

}

Window * Renderer::OpenWindow(uint32_t size_x, uint32_t size_y, std::string name, void * nativeWindow)
{
  _window = new Window(this, size_x, size_y, name, nativeWindow);
  return		_window;
}

bool Renderer::Run()
{
  if (nullptr != _window) {
    return _window->Update();
  }
  return true;
}

const VkInstance Renderer::GetVulkanInstance() const
{
  return _instance;
}

const VkPhysicalDevice Renderer::GetVulkanPhysicalDevice() const
{
  return _gpu;
}

const VkDevice Renderer::GetVulkanDevice() const
{
  return _device;
}

const VkQueue Renderer::GetVulkanQueue() const
{
  return _queue;
}

const uint32_t Renderer::GetVulkanGraphicsQueueFamilyIndex() const
{
  return _graphics_family_index;
}

const uint32_t Renderer::GetVulkanComputeQueueFamilyIndex() const
{
  return _compute_family_index;
}


const VkPhysicalDeviceProperties & Renderer::GetVulkanPhysicalDeviceProperties() const
{
  return _gpu_properties;
}

const VkPhysicalDeviceMemoryProperties & Renderer::GetVulkanPhysicalDeviceMemoryProperties() const
{
  return _gpu_memory_properties;
}

void Renderer::_SetupLayersAndExtensions()
{
#ifdef __LIBRETRO__
  /* The front end owns the instance and the device, so nothing here runs; this
     body is also the only reference to the platform backend
     (AddRequiredPlatformInstanceExtensions lives in Platform.cpp, which the
     libretro build does not compile).  Leaving it compiled would make the core
     carry an undefined symbol that a non-lazy front end refuses to load. */
  return;
#else
  _instance_extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
  AddRequiredPlatformInstanceExtensions(&_instance_extensions);

  _device_extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
#endif
}

void Renderer::_InitInstance()
{
  VkApplicationInfo application_info{};
  application_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  application_info.pApplicationName = "YABASANSHIRO";
  application_info.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
  application_info.pEngineName = "YABASANSHIRO";
  application_info.engineVersion = 1;
  application_info.apiVersion = VK_API_VERSION_1_0;


  VkInstanceCreateInfo instance_create_info{};
  instance_create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  instance_create_info.pApplicationInfo = &application_info;
  instance_create_info.enabledLayerCount = _instance_layers.size();
  instance_create_info.ppEnabledLayerNames = _instance_layers.data();
  instance_create_info.enabledExtensionCount = _instance_extensions.size();
  instance_create_info.ppEnabledExtensionNames = _instance_extensions.data();
  instance_create_info.pNext = &_debug_callback_create_info;

  ErrorCheck(vkCreateInstance(&instance_create_info, nullptr, &_instance));
}

void Renderer::_DeInitInstance()
{
  vkDestroyInstance(_instance, nullptr);
  _instance = nullptr;
}

void Renderer::_InitDevice()
{
  {
    uint32_t gpu_count = 0;
    vkEnumeratePhysicalDevices(_instance, &gpu_count, nullptr);
    std::vector<VkPhysicalDevice> gpu_list(gpu_count);
    vkEnumeratePhysicalDevices(_instance, &gpu_count, gpu_list.data());
    _gpu = gpu_list[0];
    vkGetPhysicalDeviceProperties(_gpu, &_gpu_properties);
    vkGetPhysicalDeviceMemoryProperties(_gpu, &_gpu_memory_properties);

    VkPhysicalDeviceFeatures deviceFeatures;
    vkGetPhysicalDeviceFeatures(_gpu, &deviceFeatures);

    if (deviceFeatures.tessellationShader ==  VK_TRUE && deviceFeatures.geometryShader == VK_TRUE ) {
      canUseTess = true;
    }
    else {
      canUseTess = false;
    }
  }
  {
    uint32_t family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(_gpu, &family_count, nullptr);
    std::vector<VkQueueFamilyProperties> family_property_list(family_count);
    vkGetPhysicalDeviceQueueFamilyProperties(_gpu, &family_count, family_property_list.data());

    bool found = false;
    for (uint32_t i = 0; i < family_count; ++i) {
      if (family_property_list[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
        found = true;
        _graphics_family_index = i;
      }
      if (family_property_list[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
        found = true;
        _compute_family_index = i;
      }

    }
    if (!found) {
      assert(0 && "Vulkan ERROR: Queue family supporting graphics not found.");
      std::exit(-1);
    }
  }

  if (_compute_family_index == _graphics_family_index) {

    float queue_priorities[]{ 0.0f };
    VkDeviceQueueCreateInfo device_queue_create_info{};
    device_queue_create_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    device_queue_create_info.queueFamilyIndex = _graphics_family_index;
    device_queue_create_info.queueCount = 2;
    device_queue_create_info.pQueuePriorities = queue_priorities;

    VkDeviceQueueCreateInfo infos[] = { device_queue_create_info };

    VkPhysicalDeviceFeatures features = {};
    if (canUseTess) {
      features.tessellationShader = VK_TRUE;
      features.geometryShader = VK_TRUE;
    }

    VkDeviceCreateInfo device_create_info{};
    device_create_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_create_info.pEnabledFeatures = &features;
    device_create_info.queueCreateInfoCount = 1;
    device_create_info.pQueueCreateInfos = infos;
    device_create_info.enabledExtensionCount = _device_extensions.size();
    device_create_info.ppEnabledExtensionNames = _device_extensions.data();

    ErrorCheck(vkCreateDevice(_gpu, &device_create_info, nullptr, &_device));

  }
  else {
    float queue_priorities[]{ 0.9f };
    VkDeviceQueueCreateInfo device_queue_create_info{};
    device_queue_create_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    device_queue_create_info.queueFamilyIndex = _graphics_family_index;
    device_queue_create_info.queueCount = 1;
    device_queue_create_info.pQueuePriorities = queue_priorities;

    float compute_queue_priorities[]{ 1.0f };
    VkDeviceQueueCreateInfo compute_device_queue_create_info{};
    compute_device_queue_create_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    compute_device_queue_create_info.queueFamilyIndex = _compute_family_index;
    compute_device_queue_create_info.queueCount = 1;
    compute_device_queue_create_info.pQueuePriorities = queue_priorities;

    VkDeviceQueueCreateInfo infos[] = { device_queue_create_info , compute_device_queue_create_info, };

    VkPhysicalDeviceFeatures features = {};
    if (canUseTess) {
      features.tessellationShader = VK_TRUE;
      features.geometryShader = VK_TRUE;
    }

    VkDeviceCreateInfo device_create_info{};
    device_create_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_create_info.pEnabledFeatures = &features;
    device_create_info.queueCreateInfoCount = 2;
    device_create_info.pQueueCreateInfos = infos;
    device_create_info.enabledExtensionCount = _device_extensions.size();
    device_create_info.ppEnabledExtensionNames = _device_extensions.data();

    ErrorCheck(vkCreateDevice(_gpu, &device_create_info, nullptr, &_device));
  }


  vkGetDeviceQueue(_device, _graphics_family_index, 0, &_queue);
}

void Renderer::_DeInitDevice()
{
  vkDestroyDevice(_device, nullptr);
  _device = nullptr;
}

#if BUILD_ENABLE_VULKAN_DEBUG

VKAPI_ATTR VkBool32 VKAPI_CALL
VulkanDebugCallback(
  VkDebugReportFlagsEXT		flags,
  VkDebugReportObjectTypeEXT	obj_type,
  uint64_t					src_obj,
  size_t						location,
  int32_t						msg_code,
  const char *				layer_prefix,
  const char *				msg,
  void *						user_data
)
{
  std::ostringstream stream;
  stream << "VKDBG: ";
  if (flags & VK_DEBUG_REPORT_INFORMATION_BIT_EXT) {
    stream << "INFO: ";
  }
  if (flags & VK_DEBUG_REPORT_WARNING_BIT_EXT) {
    stream << "WARNING: ";
  }
  if (flags & VK_DEBUG_REPORT_PERFORMANCE_WARNING_BIT_EXT) {
    stream << "PERFORMANCE: ";
  }
  if (flags & VK_DEBUG_REPORT_ERROR_BIT_EXT) {
    stream << "ERROR: ";
  }
  if (flags & VK_DEBUG_REPORT_DEBUG_BIT_EXT) {
    stream << "DEBUG: ";
  }
  stream << "@[" << layer_prefix << "]: ";
  stream << msg << std::endl;
  std::cout << stream.str();

#if defined(ANDROID)
  LOGE("%s", stream.str().c_str());
#endif

#if defined( _WIN32 )
  if (flags & VK_DEBUG_REPORT_ERROR_BIT_EXT) {
    //MessageBox( NULL, stream.str().c_str(), _T("Vulkan Error!"), 0 );
  }
#endif

  return false;
}

void Renderer::_SetupDebug()
{

  _debug_callback_create_info.sType = VK_STRUCTURE_TYPE_DEBUG_REPORT_CREATE_INFO_EXT;
  _debug_callback_create_info.pfnCallback = VulkanDebugCallback;
  _debug_callback_create_info.flags =
    VK_DEBUG_REPORT_INFORMATION_BIT_EXT |
    VK_DEBUG_REPORT_WARNING_BIT_EXT |
    VK_DEBUG_REPORT_PERFORMANCE_WARNING_BIT_EXT |
    VK_DEBUG_REPORT_ERROR_BIT_EXT |
    /*VK_DEBUG_REPORT_DEBUG_BIT_EXT |*/
    0;


  _instance_extensions.push_back(VK_EXT_DEBUG_REPORT_EXTENSION_NAME);
  //#if defined(ANDROID)
  //#else
  _instance_layers.push_back("VK_LAYER_KHRONOS_validation");
  //#endif

    //_instance_layers.push_back( "VK_LAYER_LUNARG_standard_validation" );
  /*
    _instance_layers.push_back( "VK_LAYER_LUNARG_threading" );
    _instance_layers.push_back( "VK_LAYER_GOOGLE_threading" );
    _instance_layers.push_back( "VK_LAYER_LUNARG_draw_state" );
    _instance_layers.push_back( "VK_LAYER_LUNARG_image" );
    _instance_layers.push_back( "VK_LAYER_LUNARG_mem_tracker" );
    _instance_layers.push_back( "VK_LAYER_LUNARG_object_tracker" );
    _instance_layers.push_back( "VK_LAYER_LUNARG_param_checker" );
    _instance_extensions.push_back( VK_EXT_DEBUG_REPORT_EXTENSION_NAME );
  */

}

PFN_vkCreateDebugReportCallbackEXT		fvkCreateDebugReportCallbackEXT = nullptr;
PFN_vkDestroyDebugReportCallbackEXT		fvkDestroyDebugReportCallbackEXT = nullptr;

void Renderer::_InitDebug()
{
  fvkCreateDebugReportCallbackEXT = (PFN_vkCreateDebugReportCallbackEXT)vkGetInstanceProcAddr(_instance, "vkCreateDebugReportCallbackEXT");
  fvkDestroyDebugReportCallbackEXT = (PFN_vkDestroyDebugReportCallbackEXT)vkGetInstanceProcAddr(_instance, "vkDestroyDebugReportCallbackEXT");
  if (nullptr == fvkCreateDebugReportCallbackEXT || nullptr == fvkDestroyDebugReportCallbackEXT) {
    assert(0 && "Vulkan ERROR: Can't fetch debug function pointers.");
    std::exit(-1);
  }

  fvkCreateDebugReportCallbackEXT(_instance, &_debug_callback_create_info, nullptr, &_debug_report);

  //	vkCreateDebugReportCallbackEXT( _instance, nullptr, nullptr, nullptr );
}

void Renderer::_DeInitDebug()
{
  fvkDestroyDebugReportCallbackEXT(_instance, _debug_report, nullptr);
  _debug_report = VK_NULL_HANDLE;
}

#else

void Renderer::_SetupDebug() {};
void Renderer::_InitDebug() {};
void Renderer::_DeInitDebug() {};

#endif // BUILD_ENABLE_VULKAN_DEBUG

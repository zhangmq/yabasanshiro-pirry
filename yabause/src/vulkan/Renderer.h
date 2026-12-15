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

#pragma once

#include "Platform.h"

#include <vector>
#include <string>

class Window;

/* Driver pipeline cache, shared by every pipeline the renderer creates for a
   device, and persisted across launches.

   Creating a pipeline makes the driver compile it.  On this device that is
   ~4 ms each and ~145 ms for the 34 pipelines a field needs, on *every* launch:
   the driver keeps nothing between runs unless the application hands back the
   cache blob it got.  The GLES driver caches its programs on disk by itself, so
   without this the two backends do not even start from the same place.

   The blob is opaque and driver-specific: a stale one is not an error, the
   driver ignores what it cannot use, so a corrupt or foreign file costs nothing
   but the read.  The path comes from the front end's save directory (see
   yabVkPipelineCacheSetPath); with no path set, nothing is persisted. */
VkPipelineCache yabVkPipelineCacheFor(VkDevice device);
void yabVkPipelineCacheSetPathProvider(const char *(*provider)(void));
void yabVkPipelineCacheSave(VkDevice device);

class Renderer
{
public:
  Renderer();
  ~Renderer();

  Window * OpenWindow(uint32_t size_x, uint32_t size_y, std::string name, void * nativeWindow);

  bool										Run();

  const VkInstance							GetVulkanInstance()	const;
  const VkPhysicalDevice						GetVulkanPhysicalDevice() const;
  const VkDevice								GetVulkanDevice() const;
  const VkQueue								GetVulkanQueue() const;
  const uint32_t								GetVulkanGraphicsQueueFamilyIndex() const;
  const uint32_t								GetVulkanComputeQueueFamilyIndex() const;
  const VkPhysicalDeviceProperties		&	GetVulkanPhysicalDeviceProperties() const;
  const VkPhysicalDeviceMemoryProperties	&	GetVulkanPhysicalDeviceMemoryProperties() const;

  Window * getWindow() { return _window; }
  void setNativeWindow(void * nativeWindow);

  bool isTessellationAvailable() { return canUseTess;  }

private:
  void _SetupLayersAndExtensions();

  void _InitInstance();
  void _DeInitInstance();

  void _InitDevice();
  void _DeInitDevice();

  void _SetupDebug();
  void _InitDebug();
  void _DeInitDebug();

  VkInstance								_instance = VK_NULL_HANDLE;
  VkPhysicalDevice						_gpu = VK_NULL_HANDLE;
  VkDevice								_device = VK_NULL_HANDLE;
  VkQueue									_queue = VK_NULL_HANDLE;
  VkQueue									_queueCompute = VK_NULL_HANDLE;
  VkPhysicalDeviceProperties				_gpu_properties = {};
  VkPhysicalDeviceMemoryProperties		_gpu_memory_properties = {};

  uint32_t	_graphics_family_index = 0;
  uint32_t _compute_family_index = 0;

  Window								*	_window = nullptr;

  std::vector<const char*>				_instance_layers;
  std::vector<const char*>				_instance_extensions;
  //	std::vector<const char*>				_device_layers;					// depricated
  std::vector<const char*>				_device_extensions;

  VkDebugReportCallbackEXT				_debug_report = VK_NULL_HANDLE;
  VkDebugReportCallbackCreateInfoEXT		_debug_callback_create_info = {};

  bool canUseTess = false;

};


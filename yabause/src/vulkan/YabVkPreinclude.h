/*  YabaSanshiro -- libretro: queue submission goes through the front end.

    The libretro Vulkan interface owns the queue, and libretro_vulkan.h requires
    lock_queue/unlock_queue around *every* submission the core makes, "even if
    queue submission happens on the same thread as retro_run()".  This renderer
    submits from several places of its own (texture uploads, the VDP1 passes,
    one-shot barriers), so none of them may call vkQueueSubmit directly.

    Window_libretro.cpp implements it.  CMake force-includes this header into
    every translation unit of the Vulkan object library (the renderer is
    third-party code that includes vulkan.h wherever it likes) together with
    volk.h, whose entry points it needs.
*/

#ifndef YAB_VK_PREINCLUDE_H
#define YAB_VK_PREINCLUDE_H

#include "volk.h"

#ifdef __cplusplus
extern "C" {
#endif

VkResult yabLibretroVkQueueSubmit(VkQueue queue, uint32_t submit_count,
                                  const VkSubmitInfo *submits, VkFence fence);
void yabLibretroVkDeviceWaitIdle(VkDevice device);
void yabLibretroVkQueueWaitIdle(void);

#ifdef __cplusplus
}
#endif

#endif

/*  YabaSanshiro -- libretro: Window backend for the Vulkan renderer.

    yabause/src/vulkan is a standalone renderer: it creates its own instance,
    device and swapchain and draws into a window it owns.  A libretro core has
    none of that -- the front end creates the device, hands it over through
    retro_hw_render_interface_vulkan, and expects the core to draw into images
    the core itself allocates and then presents with set_image.

    This file supplies the Window the rest of that renderer wants, backed by the
    front end: one colour image and one depth image per sync index (instead of
    swapchain images), the same render pass and framebuffers, and BeginRender /
    EndRender as "which slot do I draw into" and "submit it and hand it over".

    It replaces Window.cpp and the Window_* platform backends in this build.

    Timing is deliberately the same as the standalone renderer: the frame is
    recorded in one command buffer and submitted in EndRender.  Aligning it with
    the GL renderer's timing is a separate step.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

/* vulkan.hpp keeps its default dispatcher in a namespace-scope global; its
   storage has to exist exactly once in this target, and Window_libretro.cpp is
   that one place.  It is pointed at the front end's callbacks in
   yabLibretroVkSetInterface below, the same callbacks volk is filled from. */
#include "volk.h"
#include "vulkan/vulkan.hpp"
/* The header defines this macro as the definition itself; one TU has to spell it
   out, and this is that TU (see the comment above). */
VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

#include "Window.h"
#include "Renderer.h"
#include "VIDVulkan.h"

#include "libretro_vulkan.h"
#include "../libretro/log.h"
#include "../yab_probe.h"

/* libretro.c: "<save directory>/yabasanshiro.vkpipe", or NULL when the front
   end gave no save directory. */
extern "C" const char * yabLibretroVkCachePath(void);

namespace {

/* What libretro.c hands over once the front end has created the device.  One
   process, one context: the renderer is a singleton too. */
retro_hw_render_interface_vulkan *g_iface;

struct Slot {
   VkImage        image;      /* ours; the front end makes its own view of it */
   VkDeviceMemory memory;
   VkImageView    view;       /* for our framebuffer */
   VkImageViewCreateInfo view_info;  /* handed to set_image as create_info */
   VkImageView    depth_view;
   VkImage        depth;
   VkDeviceMemory depth_memory;
   /* One per variant of the window's pass. */
   VkFramebuffer  framebuffer[5];
};

Slot g_slot[8];
uint32_t g_slot_count;
uint32_t g_slot_current;
uint32_t g_slot_mask;      /* what get_sync_index_mask() answered last */
bool g_up;
uint32_t g_width, g_height;

/* What set_image hands over.  The header is explicit that the struct is not
   copied ("the data in the pointer to the image struct will not be copied as the
   pNext field in create_info cannot be reliably deep-copied"), and a front end
   may look at it later than the refresh call: RetroArch stores the pointer
   (vulkan_set_image: vk->hw.image = image) and dereferences it again when it
   re-renders a cached frame -- which is exactly what a GPU screenshot does.  A
   stack local would be a dangling pointer by then (garbage image handle in the
   front end's copy pass: crash in the driver, or a black shot), so each slot
   owns one for as long as its image exists. */
retro_vulkan_image g_slot_image[8];

VkFormat color_format(void)
{
   /* What set_image hands to the front end: one of the formats
      libretro_vulkan.h allows, and what the render pass below uses. */
   return VK_FORMAT_B8G8R8A8_UNORM;
}

bool format_has_stencil(VkFormat format)
{
   return format == VK_FORMAT_D32_SFLOAT_S8_UINT ||
          format == VK_FORMAT_D24_UNORM_S8_UINT ||
          format == VK_FORMAT_D16_UNORM_S8_UINT;
}

/* TEMPORARY probe (depthfmt=d16|d24s8): the window's depth attachment format,
   so its cost can be measured without a build per format.  The default is what
   this port has always used.  Every choice carries a stencil plane: the VDP2
   window masks live in it, so a depth format without S8 cannot render them
   (that is why the probe no longer offers a plain D16/D32). */
VkFormat probe_depth_format(void)
{
   const char *v = yab_probe_value("depthfmt");
   if (v != NULL) {
      if (strcmp(v, "d16") == 0)
         return VK_FORMAT_D16_UNORM_S8_UINT;
      if (strcmp(v, "d24s8") == 0)
         return VK_FORMAT_D24_UNORM_S8_UINT;
   }
   return VK_FORMAT_D32_SFLOAT_S8_UINT;
}

const char *depth_format_name(VkFormat format)
{
   switch (format) {
   case VK_FORMAT_D32_SFLOAT_S8_UINT: return "D32S8";
   case VK_FORMAT_D24_UNORM_S8_UINT:  return "D24S8";
   case VK_FORMAT_D32_SFLOAT:         return "D32";
   case VK_FORMAT_D16_UNORM_S8_UINT:  return "D16S8";
   default:                           return "?";
   }
}

/* The render pass every slot's framebuffer is built from.  It is created once
   and kept: the renderer builds its pipelines against it during init, and a new
   pass object would make those pipelines incompatible. */
VkRenderPass make_window_pass(VkFormat depth_format, VkAttachmentLoadOp color_load,
                              VkAttachmentLoadOp depth_load,
                              VkAttachmentStoreOp depth_store,
                              VkAttachmentLoadOp stencil_load)
{
   VkAttachmentDescription attachments[2];
   VkAttachmentReference color_ref, depth_ref;
   VkSubpassDescription subpass;
   VkSubpassDependency dep;
   VkRenderPassCreateInfo pass_info;
   VkRenderPass pass = VK_NULL_HANDLE;

   memset(attachments, 0, sizeof(attachments));
   attachments[0].format        = color_format();
   attachments[0].samples       = VK_SAMPLE_COUNT_1_BIT;
   /* CLEAR normally.  A probe variant leaves the stale picture instead, to
      measure what the clear of the colour attachment costs by itself; anything
      the field does not cover then shows the previous field. */
   attachments[0].loadOp        = color_load;
   attachments[0].storeOp       = VK_ATTACHMENT_STORE_OP_STORE;
   attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   /* GENERAL: the field ends with VIDVulkan::blitSubRenderTarget() moving the
      picture into the front end's image and leaving it in GENERAL, and
      libretro_vulkan.h guarantees the front end will not transition an image the
      core advertises as GENERAL.  A read-only layout here would be a lie the
      front end acts on. */
   attachments[0].finalLayout   = VK_IMAGE_LAYOUT_GENERAL;
   attachments[1].format        = depth_format;
   attachments[1].samples       = VK_SAMPLE_COUNT_1_BIT;
   /* The depth is written by the layers as a priority staircase, and only a pass
      that resumes the field after a VDP2 effect layer reads it again: that pass
      loads it, so on such a field the depth has to be stored.  Every other field
      never looks at it after the pass, so keeping it in the tile memory is
      enough.  Both are the same pass to the pipeline cache (load/store ops are
      not part of pass compatibility), which is why the variant is a pass object
      chosen per field rather than a second pipeline set. */
   attachments[1].loadOp        = depth_load;
   attachments[1].storeOp       = depth_store;
   /* The VDP2 window masks are rasterised into this plane at the top of the
      pass and every layer tests it (see VdpWindowTest), so it is cleared with
      the depth.  A pass that resumes the field after a VDP2 effect layer keeps
      what the earlier half of the field wrote, which is why the load op is a
      parameter: those masks are as much a part of the field as the depth
      staircase the layers wrote. */
   attachments[1].stencilLoadOp = stencil_load;
   attachments[1].stencilStoreOp= depth_store;
   attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   attachments[1].finalLayout   = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

   color_ref.attachment = 0;
   color_ref.layout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
   depth_ref.attachment = 1;
   depth_ref.layout     = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

   memset(&subpass, 0, sizeof(subpass));
   subpass.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
   subpass.colorAttachmentCount    = 1;
   subpass.pColorAttachments       = &color_ref;
   subpass.pDepthStencilAttachment = &depth_ref;

   memset(&dep, 0, sizeof(dep));
   dep.srcSubpass    = VK_SUBPASS_EXTERNAL;
   dep.dstSubpass    = 0;
   dep.srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
   dep.dstStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
   dep.srcAccessMask = 0;
   dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

   memset(&pass_info, 0, sizeof(pass_info));
   pass_info.sType          = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
   pass_info.attachmentCount= 2;
   pass_info.pAttachments   = attachments;
   pass_info.subpassCount   = 1;
   pass_info.pSubpasses     = &subpass;
   pass_info.dependencyCount= 1;
   pass_info.pDependencies  = &dep;
   if (vkCreateRenderPass(g_iface->device, &pass_info, NULL, &pass) != VK_SUCCESS)
      return VK_NULL_HANDLE;
   return pass;
}

/* Every variant of the window's pass, or none of them: the renderer asks for
   them together and a half-built set would be a field with the wrong
   attachment handling rather than a visible failure.

   0 depth stored, 1 depth left in tile memory, 2 depth neither cleared nor
   stored, 3 colour not cleared (depth cleared), 4 neither cleared. */
bool create_window_passes(VkFormat depth_format, VkRenderPass out[5])
{
   out[0] = make_window_pass(depth_format, VK_ATTACHMENT_LOAD_OP_CLEAR,
                             VK_ATTACHMENT_LOAD_OP_CLEAR,
                             VK_ATTACHMENT_STORE_OP_STORE,
                             VK_ATTACHMENT_LOAD_OP_CLEAR);
   out[1] = make_window_pass(depth_format, VK_ATTACHMENT_LOAD_OP_CLEAR,
                             VK_ATTACHMENT_LOAD_OP_CLEAR,
                             VK_ATTACHMENT_STORE_OP_DONT_CARE,
                             VK_ATTACHMENT_LOAD_OP_CLEAR);
   out[2] = make_window_pass(depth_format, VK_ATTACHMENT_LOAD_OP_CLEAR,
                             VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                             VK_ATTACHMENT_STORE_OP_DONT_CARE,
                             VK_ATTACHMENT_LOAD_OP_CLEAR);
   out[3] = make_window_pass(depth_format, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                             VK_ATTACHMENT_LOAD_OP_CLEAR,
                             VK_ATTACHMENT_STORE_OP_DONT_CARE,
                             VK_ATTACHMENT_LOAD_OP_CLEAR);
   out[4] = make_window_pass(depth_format, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                             VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                             VK_ATTACHMENT_STORE_OP_DONT_CARE,
                             VK_ATTACHMENT_LOAD_OP_CLEAR);
   for (int v = 0; v < 5; v++)
      if (out[v] == VK_NULL_HANDLE) {
         for (int w = 0; w < 5; w++)
            if (out[w] != VK_NULL_HANDLE) {
               vkDestroyRenderPass(g_iface->device, out[w], NULL);
               out[w] = VK_NULL_HANDLE;
            }
         return false;
      }
   return true;
}


void destroy_slot(Slot *s)
{
   for (int v = 0; v < 5; v++)
      if (s->framebuffer[v] != VK_NULL_HANDLE)
         vkDestroyFramebuffer(g_iface->device, s->framebuffer[v], NULL);
   if (s->view != VK_NULL_HANDLE)
      vkDestroyImageView(g_iface->device, s->view, NULL);
   if (s->depth_view != VK_NULL_HANDLE)
      vkDestroyImageView(g_iface->device, s->depth_view, NULL);
   if (s->image != VK_NULL_HANDLE)
      vkDestroyImage(g_iface->device, s->image, NULL);
   if (s->memory != VK_NULL_HANDLE)
      vkFreeMemory(g_iface->device, s->memory, NULL);
   if (s->depth != VK_NULL_HANDLE)
      vkDestroyImage(g_iface->device, s->depth, NULL);
   if (s->depth_memory != VK_NULL_HANDLE)
      vkFreeMemory(g_iface->device, s->depth_memory, NULL);
   /* The hand-off record names this slot's image: retract it in the same step,
      so a front end that looks at it between destroy and rebuild sees nothing
      rather than a freed handle. */
   if (s >= g_slot && s < g_slot + 8)
      memset(&g_slot_image[s - g_slot], 0, sizeof(g_slot_image[0]));
   memset(s, 0, sizeof(*s));
}

bool make_image(VkFormat format, VkImageCreateFlags flags, VkImageUsageFlags usage,
                Slot *s, VkImage *image, VkDeviceMemory *memory, VkImageView *view,
                VkImageAspectFlags aspect)
{
   VkImageCreateInfo info;
   VkImageViewCreateInfo view_info;
   VkMemoryRequirements req;
   VkMemoryAllocateInfo alloc;
   uint32_t type;
   VkDeviceMemory mem;
   VkImage img;

   memset(&info, 0, sizeof(info));
   info.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   info.imageType     = VK_IMAGE_TYPE_2D;
   info.format        = format;
   info.extent.width  = g_width;
   info.extent.height = g_height;
   info.extent.depth  = 1;
   info.mipLevels     = 1;
   info.arrayLayers   = 1;
   info.samples       = VK_SAMPLE_COUNT_1_BIT;
   info.flags         = flags;
   info.tiling        = VK_IMAGE_TILING_OPTIMAL;
   info.usage         = usage;
   info.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
   info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   if (vkCreateImage(g_iface->device, &info, NULL, &img) != VK_SUCCESS)
      return false;
   vkGetImageMemoryRequirements(g_iface->device, img, &req);
   type = 0;
   {
      VkPhysicalDeviceMemoryProperties props;
      uint32_t i;
      vkGetPhysicalDeviceMemoryProperties(g_iface->gpu, &props);
      for (i = 0; i < props.memoryTypeCount; i++) {
         if ((req.memoryTypeBits & (1u << i)) &&
             (props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            type = i;
            break;
         }
      }
   }
   memset(&alloc, 0, sizeof(alloc));
   alloc.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.allocationSize  = req.size;
   alloc.memoryTypeIndex = type;
   if (vkAllocateMemory(g_iface->device, &alloc, NULL, &mem) != VK_SUCCESS) {
      vkDestroyImage(g_iface->device, img, NULL);
      return false;
   }
   vkBindImageMemory(g_iface->device, img, mem, 0);

   memset(&view_info, 0, sizeof(view_info));
   view_info.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   view_info.image    = img;
   view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
   view_info.format   = format;
   view_info.subresourceRange.aspectMask = aspect;
   view_info.subresourceRange.levelCount = 1;
   view_info.subresourceRange.layerCount = 1;
   if (vkCreateImageView(g_iface->device, &view_info, NULL, view) != VK_SUCCESS) {
      vkFreeMemory(g_iface->device, mem, NULL);
      vkDestroyImage(g_iface->device, img, NULL);
      return false;
   }
   (void)s;
   *image  = img;
   *memory = mem;
   return true;
}

/* One sync slot: the colour image the front end samples (and the blit writes),
   its depth image, the view create info set_image hands over, and the
   framebuffer the window pass renders into.  Split out so a resize can rebuild
   the slots without touching the pass (the pipelines the renderer built at init
   have to stay compatible with it). */
bool create_slot(uint32_t i, const VkRenderPass passes[5], VkFormat depth_format)
{
   VkFramebufferCreateInfo fb;
   VkImageView views[2];
   Slot *s = &g_slot[i];

   memset(s, 0, sizeof(*s));
   /* MUTABLE_FORMAT: libretro_vulkan.h asks for it on 8-bit formats so the front
      end may reinterpret the texture as sRGB or not (it keys on
      create_info.format and builds its own view).
      TRANSFER_DST: VIDVulkan::blitSubRenderTarget() writes this image with
      vkCmdBlitImage, and libretro_vulkan.h only mandates TRANSFER_SRC and
      SAMPLED.  Without it the blit is invalid usage -- black frame on most
      drivers, silently tolerated by NVIDIA. */
   if (!make_image(color_format(), VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                   s, &s->image, &s->memory, &s->view, VK_IMAGE_ASPECT_COLOR_BIT) ||
       !make_image(depth_format, 0,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                    s, &s->depth, &s->depth_memory, &s->depth_view,
                    VK_IMAGE_ASPECT_DEPTH_BIT |
                    (format_has_stencil(depth_format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0))) {
      LOG_WARN("vkr: window image %u failed", i);
      return false;
   }
   /* The front end reinterprets the texture from this (sRGB on/off), so it needs
      the real create info, not just the handle -- it keys on create_info.image
      to tell "the core has a picture" apart from its own fallback texture. */
   memset(&s->view_info, 0, sizeof(s->view_info));
   s->view_info.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   s->view_info.image                           = s->image;
   s->view_info.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
   s->view_info.format                          = color_format();
   s->view_info.components.r                    = VK_COMPONENT_SWIZZLE_IDENTITY;
   s->view_info.components.g                    = VK_COMPONENT_SWIZZLE_IDENTITY;
   s->view_info.components.b                    = VK_COMPONENT_SWIZZLE_IDENTITY;
   s->view_info.components.a                    = VK_COMPONENT_SWIZZLE_IDENTITY;
   s->view_info.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
   s->view_info.subresourceRange.baseMipLevel   = 0;
   s->view_info.subresourceRange.levelCount     = 1;
   s->view_info.subresourceRange.baseArrayLayer = 0;
   s->view_info.subresourceRange.layerCount     = 1;
   /* The hand-off record (see g_slot_image): keep it in sync with the view it
      describes, and republish it on every rebuild. */
   g_slot_image[i].image_view   = s->view;
   g_slot_image[i].image_layout = VK_IMAGE_LAYOUT_GENERAL;
   g_slot_image[i].create_info  = s->view_info;
   views[0] = s->view;
   views[1] = s->depth_view;
   memset(&fb, 0, sizeof(fb));
   fb.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
   fb.attachmentCount = 2;
   fb.pAttachments    = views;
   fb.width           = g_width;
   fb.height          = g_height;
   fb.layers          = 1;
   for (int v = 0; v < 5; v++) {
      fb.renderPass = passes[v];
      if (vkCreateFramebuffer(g_iface->device, &fb, NULL, &s->framebuffer[v]) != VK_SUCCESS) {
         LOG_WARN("vkr: window framebuffer %u (variant %d) failed", i, v);
         s->framebuffer[v] = VK_NULL_HANDLE;
         return false;
      }
   }
   return true;
}

} /* namespace */

/* What this core needs from the front end's instance.

   libretro_vulkan.h: "a core version of 1.1 should be requested. Features beyond
   that can be requested with extensions. Vulkan 1.0 is only appropriate for
   legacy cores".  The shaders are built for Vulkan 1.1 / SPIR-V 1.3 (see
   VkShaderCompileShaderc.cpp), and a module whose SPIR-V version is newer than
   the instance makes vkCreateShaderModule invalid
   (VUID-VkShaderModuleCreateInfo-pCode-08737), so the core has to say what it
   needs instead of relying on the front end's default.  RetroArch upgrades its
   default to 1.1 on its own; a front end that honours this callback will do the
   same, and one that clamps us to 1.0 is a front end this renderer cannot run
   on.

   Registered through RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE
   before SET_HW_RENDER: the front end creates the instance at SET_HW_RENDER
   time, so the application info has to be there first.  interface_version is 1
   on purpose -- v2 would also require create_device, and this core takes the
   front end's device (see yabLibretroVkSetInterface). */
namespace {
const VkApplicationInfo * negotiationApplicationInfo()
{
   static const VkApplicationInfo info = {
      VK_STRUCTURE_TYPE_APPLICATION_INFO,   /* sType */
      nullptr,                              /* pNext */
      "YabaSanshiro",                       /* pApplicationName */
      1,                                    /* applicationVersion */
      "YabaSanshiro libretro Vulkan",       /* pEngineName */
      1,                                    /* engineVersion */
      VK_API_VERSION_1_1                    /* apiVersion */
   };
   return &info;
}

static const retro_hw_render_context_negotiation_interface_vulkan g_negotiation = {
   RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN,
   1,                          /* interface_version: v1, get_application_info only */
   negotiationApplicationInfo, /* get_application_info */
   nullptr                     /* create_device (front end's) */
};
} /* namespace */

extern "C" const void * yabLibretroVkNegotiationInterface(void)
{
   return &g_negotiation;
}

/* Called by libretro.c once RETRO_HW_RENDER has been negotiated.
   The front end owns the instance and the device, and libretro_vulkan.h hands
   out the two callbacks that resolve entry points ("Allows a core to fetch all
   its needed symbols without having to link against the loader itself"): volk
   is pointed at the instance-level one here and fills the rest from it. */
extern "C" void yabLibretroVkSetInterface(void *iface)
{
   g_iface = (retro_hw_render_interface_vulkan *)iface;
   /* The renderer is written against this interface version; a mismatch means
      the struct layout past interface_version is not ours to read. */
   if (g_iface != NULL &&
       g_iface->interface_version != RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION) {
      LOG_WARN("vkr: front end speaks Vulkan interface v%u, this core wants v%u",
               g_iface->interface_version,
               (unsigned)RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION);
      g_iface = NULL;
      return;
   }
   if (g_iface != NULL) {
      volkInitializeCustom(g_iface->get_instance_proc_addr);
#if defined(VK_HEADER_VERSION) && VK_HEADER_VERSION >= 300
      vk::detail::defaultDispatchLoaderDynamic.init(g_iface->instance,
            g_iface->get_instance_proc_addr, g_iface->device,
            g_iface->get_device_proc_addr);
#else
      vk::defaultDispatchLoaderDynamic.init(g_iface->instance,
            g_iface->get_instance_proc_addr, g_iface->device,
            g_iface->get_device_proc_addr);
#endif
   }
}

/* The renderer's device layer asks for these (Renderer.cpp, libretro build). */
extern "C" VkInstance yabLibretroVkInstance(void)
{
   return g_iface != NULL ? g_iface->instance : VK_NULL_HANDLE;
}
extern "C" VkPhysicalDevice yabLibretroVkGpu(void)
{
   return g_iface != NULL ? g_iface->gpu : VK_NULL_HANDLE;
}
extern "C" VkDevice yabLibretroVkDeviceHandle(void)
{
   return g_iface != NULL ? g_iface->device : VK_NULL_HANDLE;
}
extern "C" VkQueue yabLibretroVkQueueHandle(void)
{
   return g_iface != NULL ? g_iface->queue : VK_NULL_HANDLE;
}
extern "C" uint32_t yabLibretroVkQueueIndex(void)
{
   return g_iface != NULL ? g_iface->queue_index : 0;
}

/* The bootstrap: mirror the standalone's window step (open the window, hand the
   renderer to VIDVulkan) with the front end's device.  It deliberately does not
   initialise the renderer: VideoInit() -> CVIDVulkan.Init() does that when
   YabauseInit() runs right after this, and calling it here as well would run
   VIDVulkan::init() twice on the same objects. */
extern "C" int yabLibretroVkAttachRenderer(unsigned width, unsigned height)
{
   static Renderer *renderer;

   if (g_iface == NULL)
      return -1;
   /* Instance-level entry points first (the Renderer ctor queries the physical
      device properties), then the device-level ones. */
   volkLoadInstance(g_iface->instance);
   volkLoadDevice(g_iface->device);
   /* Where the driver cache blob goes: the save directory the front end gave
      this load (libretro.c owns that string).  Set before new Renderer(), which
      creates the cache from it. */
   yabVkPipelineCacheSetPathProvider(yabLibretroVkCachePath);
   if (renderer == NULL)
      renderer = new Renderer();
   renderer->OpenWindow(width, height, "yabause libretro", NULL);
   VIDVulkan::getInstance()->setRenderer(renderer);
   return 0;
}

extern "C" int yabLibretroVkUp(void)
{
   return g_iface != NULL && g_up ? 1 : 0;
}

/* Every submission this renderer makes itself has to take the front end's
   queue lock: libretro_vulkan.h says so for *any* submission, "even if queue
   submission happens on the same thread as retro_run()".  The old path submits
   from a handful of places (texture uploads, the two VDP1 passes, a few
   one-shot barriers), so they all go through here. */
extern "C" VkResult yabLibretroVkQueueSubmit(VkQueue queue, uint32_t submit_count,
                                            const VkSubmitInfo *submits, VkFence fence)
{
   VkResult res;
   if (g_iface == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;
   if (g_iface->lock_queue)
      g_iface->lock_queue(g_iface->handle);
   res = vkQueueSubmit(queue, submit_count, submits, fence);
   if (g_iface->unlock_queue)
      g_iface->unlock_queue(g_iface->handle);
   return res;
}

/* vkDeviceWaitIdle touches the queue the front end submits on, so it needs the
   same lock a submission does (libretro_vulkan.h: "If the core submits command
   buffers itself to any of the queues provided in this interface, the core must
   lock and unlock the frontend from racing on the VkQueue"). */
extern "C" void yabLibretroVkDeviceWaitIdle(VkDevice device)
{
   if (g_iface == NULL) {
      vkDeviceWaitIdle(device);
      return;
   }
   if (g_iface->lock_queue)
      g_iface->lock_queue(g_iface->handle);
   vkDeviceWaitIdle(device);
   if (g_iface->unlock_queue)
      g_iface->unlock_queue(g_iface->handle);
}


/* The field's command buffer, remembered from Vdp2DrawEnd and handed over at the
   present point. */
/* One completion semaphore per slot: the renderer submits the field itself and
   signals this one, and the front end waits on it before sampling the image --
   the contract's "image plus semaphores" form of set_image.  Created on first
   use, reused for the lifetime of the window. */
static VkSemaphore g_slot_sem[8] = { VK_NULL_HANDLE };
extern "C" VkSemaphore yabLibretroVkSlotSemaphore(unsigned slot)
{
   if (slot >= 8 || g_iface == NULL)
      return VK_NULL_HANDLE;
   if (g_slot_sem[slot] == VK_NULL_HANDLE) {
      VkSemaphoreCreateInfo sci = {};
      sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
      if (vkCreateSemaphore(g_iface->device, &sci, NULL, &g_slot_sem[slot]) != VK_SUCCESS)
         g_slot_sem[slot] = VK_NULL_HANDLE;
   }
   return g_slot_sem[slot];
}
static VkCommandBuffer g_pending_cmd;
static unsigned        g_pending_slot;
static bool            g_pending_valid;

extern "C" void yabLibretroVkFrameRecorded(VkCommandBuffer cmd, unsigned slot)
{
   if (cmd == VK_NULL_HANDLE || slot >= 8)
      return;
   g_pending_cmd   = cmd;
   g_pending_slot  = slot;
   g_pending_valid = true;
}

/* Hand this field's picture to the front end.  Called from YuiSwapBuffers(),
   i.e. the engine's present point, which is where the standalone and the
   Android host present from too.

   The front end submits it in its own submission, right before it samples the
   image, so ordering between our rendering and its read comes for free, no
   queue lock is needed and its own fences pace the ring.  A front end without
   set_command_buffers cannot be served: making this core submit and fence the
   frame is exactly the waiting the three-slot hand-off exists to avoid. */
extern "C" int yabLibretroVkPresentFrame(void)
{
   VkCommandBuffer cmd;
   unsigned slot;

   if (!g_pending_valid || g_iface == NULL || g_iface->set_image == NULL)
      return -1;
   cmd  = g_pending_cmd;
   slot = g_pending_slot;
   g_pending_valid = false;

   /* The slot's own record, not a stack copy: the front end may keep the pointer
      past this call (see g_slot_image). */
   /* The renderer already submitted the field and signalled this slot's
      semaphore (see VIDVulkan::Vdp2DrawEnd), so the image is final: the front
      end only waits for it and samples it.  No command buffer is handed over --
      the field must not be assembled at present time, or the front end's present
      would carry our whole workload and stop being a swap. */
   {
      VkSemaphore sem = yabLibretroVkSlotSemaphore(slot);
      g_iface->set_image(g_iface->handle, &g_slot_image[slot],
                         sem != VK_NULL_HANDLE ? 1u : 0u,
                         sem != VK_NULL_HANDLE ? &sem : NULL,
                         /* The renderer submits on the front end's own queue, so
                            the semaphore and the image are in that queue's
                            family; RA only copies the semaphores out of this
                            call (vulkan_set_image), so the family is nominal. */
                         0u);
   }
   (void)cmd;
   return 0;
}

/* ---- Window ------------------------------------------------------------ */

Window::Window(Renderer *renderer, uint32_t size_x, uint32_t size_y,
               std::string name, void *nativeWindow)
{
   (void)nativeWindow;
   _renderer        = renderer;
   _surface_size_x  = size_x;
   _surface_size_y  = size_y;
   _window_name     = name;
   _surface_format.format     = color_format();
   _surface_format.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
   _depth_stencil_format      = probe_depth_format();
   {
      /* A probe may ask for a format this device does not take as a depth
         attachment; then keep the one the port has always used and say so,
         rather than trade the picture for a number. */
      VkFormatProperties props;
      vkGetPhysicalDeviceFormatProperties(g_iface->gpu, _depth_stencil_format, &props);
      if ((props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) == 0) {
         LOG_WARN("vkr: %s is not a depth attachment on this device, keeping D32S8",
                  depth_format_name(_depth_stencil_format));
         _depth_stencil_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
      }
   }
   g_width  = size_x;
   g_height = size_y;
   g_up     = false;
   LOG_INFO("vulkan: window render target %ux%u, depth %s", (unsigned)size_x,
            (unsigned)size_y, depth_format_name(_depth_stencil_format));
   LOG_INFO("vkr: probe cfg \"%s\"", yab_probe_text());
}

Window::~Window()
{
   Close();
}

void Window::Close()
{
   /* Flush the driver cache while the device is still alive: the front end
      destroys it after we return, and the blob is what makes the next launch
      skip compiling every pipeline again. */
   if (g_iface != NULL && g_iface->device != VK_NULL_HANDLE)
      yabVkPipelineCacheSave(g_iface->device);
   if (!g_up)
      return;
   /* The images are handed to the front end through set_image; until the device
      is idle it may still be reading any of them (and our own submit may still
      be running), so nothing here may be destroyed before this wait. */
   yabLibretroVkDeviceWaitIdle(g_iface->device);
   for (uint32_t i = 0; i < g_slot_count; i++)
      destroy_slot(&g_slot[i]);
   for (int v = 0; v < 5; v++) {
      if (_render_pass_variant[v] != VK_NULL_HANDLE)
         vkDestroyRenderPass(g_iface->device, _render_pass_variant[v], NULL);
      _render_pass_variant[v] = VK_NULL_HANDLE;
   }
   g_up = false;
}

bool Window::Update()
{
   return _window_should_run;
}

void Window::cleanupSwapChain()
{
   /* No swapchain: the images are ours and resize() rebuilds them. */
}

void Window::resize(int width, int height)
{
   if (width <= 0 || height <= 0)
      return;
   if ((uint32_t)width == g_width && (uint32_t)height == g_height)
      return;
   g_width  = (uint32_t)width;
   g_height = (uint32_t)height;
   if (!g_up)
      return;   /* nothing built yet: the first BeginRender uses the new extent */

   /* A Saturn mode change lands here through VIDVulkan::resize().  The images
      are handed to the front end, so nothing may be destroyed while the device
      may still be reading them; and the render pass stays, because the
      pipelines the renderer built at init have to remain compatible with it. */
   yabLibretroVkDeviceWaitIdle(g_iface->device);
   for (uint32_t i = 0; i < g_slot_count; i++)
      destroy_slot(&g_slot[i]);
   for (uint32_t i = 0; i < g_slot_count; i++) {
      if (!create_slot(i, _render_pass_variant, _depth_stencil_format))
         break;
      _swapchain_images[i] = g_slot[i].image;
   }
   _depth_stencil_image_view  = g_slot[g_slot_current < g_slot_count ? g_slot_current : 0].depth_view;
   _active_swapchain_image_id = g_slot_current < g_slot_count ? g_slot_current : 0;
}

int Window::BeginRender()
{
   /* libretro_vulkan.h: if get_sync_index_mask() changes, the front end has
      torn its swapchain down and "it is safe to assume that the device is
      completely idle and all synchronization objects can be deleted right
      away".  That is the one case besides Close() where the images can go. */
   if (g_up) {
      uint32_t mask = g_iface->get_sync_index_mask(g_iface->handle);
      if (mask != g_slot_mask) {
         for (uint32_t i = 0; i < g_slot_count; i++)
            destroy_slot(&g_slot[i]);
         _swapchain_images.clear();
         g_slot_count = 0;
         g_up = false;
      }
   }

   if (!g_up) {
      /* First frame, or after the front end changed its swapchain: create the
         pass (once, shared by every slot and by the pipelines the renderer
         builds at init) and one image set per sync index. */
      uint32_t mask = g_iface->get_sync_index_mask(g_iface->handle);
      g_slot_mask = mask;

      g_slot_count = 0;
      while (g_slot_count < 8 && (mask & (1u << g_slot_count)))
         g_slot_count++;
      if (g_slot_count == 0)
         g_slot_count = 1;

      if (_render_pass_variant[0] == VK_NULL_HANDLE) {
         if (!create_window_passes(_depth_stencil_format, _render_pass_variant)) {
            LOG_WARN("vkr: window render pass failed");
            return -1;
         }
      }

      for (uint32_t i = 0; i < g_slot_count; i++)
         if (!create_slot(i, _render_pass_variant, _depth_stencil_format))
            return -1;
      /* getCurrentImage() indexes this vector by the active image id: for the
         standalone that is the swapchain, here it is the front end's image of the
         slot being drawn.  VIDVulkan::blitSubRenderTarget() is what reads it --
         the picture leaves the VDP2 sub-render-target through that blit, so an
         empty vector here is a null dst image, not just a missing picture. */
      _swapchain_images.resize(g_slot_count);
      for (uint32_t i = 0; i < g_slot_count; i++)
         _swapchain_images[i] = g_slot[i].image;
      _swapchain_image_count = g_slot_count;
      g_up = true;
      LOG_INFO("vkr: %u sync slot(s), the front end submits the frame", g_slot_count);
   }

   /* One answer per frame: the front end may answer differently per call. */
   g_slot_current = g_iface->get_sync_index(g_iface->handle);
   if (g_slot_current >= g_slot_count)
      g_slot_current = 0;
   /* Ask the front end first; RetroArch's implementation is a no-op ("already
      waited in gfx_ctx_swap_buffers") but this is where the contract puts it.
      That wait is the whole hand-off: the index we get is one the front end is
      done with, so this layer never waits for anything else. */
   if (g_iface->wait_sync_index)
      g_iface->wait_sync_index(g_iface->handle);
   _active_swapchain_image_id = g_slot_current;
   _depth_stencil_image_view  = g_slot[g_slot_current].depth_view;
   return (int)g_slot_current;
}

void Window::EndRender(std::vector<VkSemaphore> wait_semaphores)
{
   /* The renderer submits and presents in Vdp2DrawEnd (yabLibretroVkSubmitAnd
      Present); nothing is left to do here.  The semaphore list is unused
      because a libretro front end synchronises through wait_sync_index. */
   (void)wait_semaphores;
}

VkRenderPass Window::GetVulkanRenderPass()
{
   /* The renderer asks for the pass while it initialises, i.e. before the first
      field, and builds its pipelines against it, so it must never be
      VK_NULL_HANDLE.  Only the pass is created here: the per-slot images and the
      sync index belong to the frame cycle, and taking a sync index during init
      would consume a slot (and reset its fence) outside any submission. */
   if (g_slot_count == 0) {
      /* The slot count comes from the front end, not from the frame, and the
         renderer sizes its per-slot command buffers from it while it
         initialises (VulkanScene::createCommandPool -> GetFrameBufferCount), so
         it has to be known here even though no frame has run yet. */
      uint32_t mask = g_iface->get_sync_index_mask(g_iface->handle);
      g_slot_count = 0;
      while (g_slot_count < 8 && (mask & (1u << g_slot_count)))
         g_slot_count++;
      if (g_slot_count == 0)
         g_slot_count = 1;
      g_slot_mask = mask;
      _swapchain_image_count = g_slot_count;
   }
   if (_render_pass_variant[0] == VK_NULL_HANDLE &&
       !create_window_passes(_depth_stencil_format, _render_pass_variant))
      LOG_WARN("vkr: window render pass failed");
   return _render_pass_variant[0];
}
/* The pass ends in GENERAL: blitSubRenderTarget() moves the picture into the
   front end's image and leaves that image in GENERAL, and the field's own
   colour attachment is where the renderer resumes it. */
VkImageLayout Window::getColorFinalLayout()  { return VK_IMAGE_LAYOUT_GENERAL; }
VkExtent2D Window::GetVulkanSurfaceSize()
{
   VkExtent2D e;
   e.width  = g_width;
   e.height = g_height;
   return e;
}
VkImage Window::GetVulkanActiveImage()
{
   return g_slot[g_slot_current].image;
}

VkFramebuffer Window::GetVulkanActiveFramebuffer()
{
   return g_slot[g_slot_current].framebuffer[0];
}

/* TEMPORARY probe (depthpass=0|1|2): force a depth variant instead of the
   per-field choice, so the variants can be measured on the same content. */
int Window::GetVulkanPassVariant(bool want_depth_store)
{
   int forced = yab_probe_int("depthpass", -1);
   if (forced >= 0 && forced <= 4)
      return forced;
   return want_depth_store ? 0 : 1;
}

VkRenderPass Window::GetVulkanRenderPassVariant(int variant)
{
   if (variant < 0 || variant > 4 || _render_pass_variant[variant] == VK_NULL_HANDLE)
      return _render_pass_variant[0];
   return _render_pass_variant[variant];
}

VkFramebuffer Window::GetVulkanFramebufferVariant(int variant)
{
   if (variant < 0 || variant > 4)
      variant = 0;
   return g_slot[g_slot_current].framebuffer[variant];
}

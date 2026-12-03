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
   VkFramebuffer  framebuffer;
};

Slot g_slot[8];
uint32_t g_slot_count;
uint32_t g_slot_current;
uint32_t g_slot_mask;      /* what get_sync_index_mask() answered last */
bool g_up;
uint32_t g_width, g_height;
/* One fence per slot, for the fallback model where this core submits its own
   frame command buffer (front ends without set_command_buffers).  The slot is
   only handed out again once its fence has signalled, which is the pattern
   libretro_vulkan.h describes for cores that submit themselves. */
VkFence g_slot_fence[8];
bool g_own_submit;         /* set_command_buffers was not available */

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

/* The render pass every slot's framebuffer is built from.  It is created once
   and kept: the renderer builds its pipelines against it during init, and a new
   pass object would make those pipelines incompatible. */
VkRenderPass make_window_pass(VkFormat depth_format)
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
   attachments[0].loadOp        = VK_ATTACHMENT_LOAD_OP_CLEAR;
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
   attachments[1].loadOp        = VK_ATTACHMENT_LOAD_OP_CLEAR;
   attachments[1].storeOp       = VK_ATTACHMENT_STORE_OP_DONT_CARE;
   attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
   attachments[1].stencilStoreOp= VK_ATTACHMENT_STORE_OP_DONT_CARE;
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


void destroy_slot(Slot *s)
{
   if (s->framebuffer != VK_NULL_HANDLE)
      vkDestroyFramebuffer(g_iface->device, s->framebuffer, NULL);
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
bool create_slot(uint32_t i, VkRenderPass pass)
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
       !make_image(VK_FORMAT_D32_SFLOAT_S8_UINT, 0,
                   VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                   s, &s->depth, &s->depth_memory, &s->depth_view,
                   VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) {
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
   fb.renderPass      = pass;
   fb.attachmentCount = 2;
   fb.pAttachments    = views;
   fb.width           = g_width;
   fb.height          = g_height;
   fb.layers          = 1;
   if (vkCreateFramebuffer(g_iface->device, &fb, NULL, &s->framebuffer) != VK_SUCCESS) {
      LOG_WARN("vkr: window framebuffer %u failed", i);
      return false;
   }
   return true;
}

} /* namespace */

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
      vk::defaultDispatchLoaderDynamic.init(g_iface->instance,
            g_iface->get_instance_proc_addr, g_iface->device,
            g_iface->get_device_proc_addr);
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

/* Off-screen grab of the picture the frame produced, for the cases where the
   front end's own screenshot path cannot be used.  Gated by the environment so
   it costs nothing when unset:
      YAB_VK_DUMP=<prefix>    write <prefix>NNNN.ppm every <every> frames
      YAB_VK_DUMP_EVERY=<n>   (default 120)
   The copy is recorded into the frame's own command buffer (see
   yabLibretroVkRecordFrameDump, called from Vdp2DrawEnd just before
   vkEndCommandBuffer), so it is ordered with the frame in both submission
   models; the read happens at the start of the next frame after a device wait,
   which is the only way to know the copy has landed when the front end owns
   the submission. */
struct DumpTarget {
   VkBuffer       buffer;
   VkDeviceMemory memory;
   bool           recorded;
   unsigned       index;
   uint32_t       width, height;   /* extent it was allocated (and recorded) at */
};
DumpTarget g_dump[8];
bool   g_dump_init;
bool   g_dump_on;
long   g_dump_every = 120;
long   g_dump_frames;
const char *g_dump_prefix;

static bool dump_enabled(void)
{
   if (!g_dump_init) {
      const char *e  = getenv("YAB_VK_DUMP");
      const char *ev = getenv("YAB_VK_DUMP_EVERY");
      g_dump_init   = true;
      g_dump_on     = (e != NULL && e[0] != '\0');
      g_dump_prefix = e;
      if (ev != NULL && atoi(ev) > 0)
         g_dump_every = atoi(ev);
   }
   return g_dump_on;
}

static bool dump_ensure(DumpTarget *d, uint32_t width, uint32_t height)
{
   VkBufferCreateInfo bci;
   VkMemoryRequirements req;
   VkMemoryAllocateInfo mai;
   VkDeviceSize size = (VkDeviceSize)width * height * 4;
   uint32_t type = 0;

   if (d->buffer != VK_NULL_HANDLE) {
      if (d->width == width && d->height == height)
         return true;
      /* The extent changed under us (a Saturn mode change): the copy would
         overrun a buffer sized for the previous mode. */
      if (d->memory != VK_NULL_HANDLE)
         vkFreeMemory(g_iface->device, d->memory, NULL);
      vkDestroyBuffer(g_iface->device, d->buffer, NULL);
      d->buffer = VK_NULL_HANDLE;
      d->memory = VK_NULL_HANDLE;
   }
   memset(&bci, 0, sizeof(bci));
   bci.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   bci.size        = size;
   bci.usage       = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
   if (vkCreateBuffer(g_iface->device, &bci, NULL, &d->buffer) != VK_SUCCESS)
      return false;
   vkGetBufferMemoryRequirements(g_iface->device, d->buffer, &req);
   {
      VkPhysicalDeviceMemoryProperties props;
      VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                   VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
      uint32_t i;
      vkGetPhysicalDeviceMemoryProperties(g_iface->gpu, &props);
      for (i = 0; i < props.memoryTypeCount; i++) {
         if ((req.memoryTypeBits & (1u << i)) &&
             (props.memoryTypes[i].propertyFlags & want) == want) {
            type = i;
            break;
         }
      }
   }
   memset(&mai, 0, sizeof(mai));
   mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   mai.allocationSize  = req.size;
   mai.memoryTypeIndex = type;
   if (vkAllocateMemory(g_iface->device, &mai, NULL, &d->memory) != VK_SUCCESS) {
      vkDestroyBuffer(g_iface->device, d->buffer, NULL);
      d->buffer = VK_NULL_HANDLE;
      return false;
   }
   vkBindBufferMemory(g_iface->device, d->buffer, d->memory, 0);
   d->width  = width;
   d->height = height;
   return true;
}

/* Called from VIDVulkan::Vdp2DrawEnd with the frame's command buffer, before it
   is ended, so the copy becomes part of the frame. */
extern "C" void yabLibretroVkRecordFrameDump(VkCommandBuffer cmd, unsigned slot)
{
   VkImageMemoryBarrier ib;
   VkBufferImageCopy region;
   DumpTarget *d;

   if (g_iface == NULL || cmd == VK_NULL_HANDLE || !dump_enabled())
      return;
   if (slot >= 8)
      return;
   g_dump_frames++;
   if (g_dump_frames % g_dump_every != 0)
      return;
   d = &g_dump[slot];
   if (!dump_ensure(d, g_width, g_height))
      return;
   memset(&ib, 0, sizeof(ib));
   ib.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   ib.srcAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_TRANSFER_WRITE_BIT;
   ib.dstAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
   ib.oldLayout           = VK_IMAGE_LAYOUT_GENERAL;
   ib.newLayout           = VK_IMAGE_LAYOUT_GENERAL;
   ib.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   ib.image               = g_slot[slot].image;
   ib.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   ib.subresourceRange.levelCount = 1;
   ib.subresourceRange.layerCount = 1;
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                        0, NULL, 0, NULL, 1, &ib);
   memset(&region, 0, sizeof(region));
   region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   region.imageSubresource.layerCount = 1;
   region.imageExtent.width  = g_width;
   region.imageExtent.height = g_height;
   region.imageExtent.depth  = 1;
   vkCmdCopyImageToBuffer(cmd, g_slot[slot].image, VK_IMAGE_LAYOUT_GENERAL,
                          d->buffer, 1, &region);
   d->recorded = true;
   d->index    = (unsigned)g_dump_frames;
}

static bool dump_needs_flush(void)
{
   uint32_t i;
   if (!g_dump_on)
      return false;
   for (i = 0; i < 8; i++)
      if (g_dump[i].recorded)
         return true;
   return false;
}

/* Call after the device is idle. */
static void dump_flush(void)
{
   uint32_t i;
   for (i = 0; i < 8; i++) {
      DumpTarget *d = &g_dump[i];
      VkDeviceSize size;
      void *mapped = NULL;
      char path[1024];
      FILE *fp;
      uint32_t y;

      if (!d->recorded)
         continue;
      d->recorded = false;
      size = (VkDeviceSize)d->width * d->height * 4;
      if (vkMapMemory(g_iface->device, d->memory, 0, size, 0, &mapped) != VK_SUCCESS)
         continue;
      snprintf(path, sizeof(path), "%s%04u.ppm", g_dump_prefix, d->index);
      fp = fopen(path, "wb");
      if (fp != NULL) {
         fprintf(fp, "P6\n%u %u\n255\n", d->width, d->height);
         for (y = 0; y < d->height; y++) {
            const uint8_t *row = (const uint8_t *)mapped + (size_t)y * d->width * 4;
            uint32_t x;
            for (x = 0; x < d->width; x++) {
               /* BGRA in memory, PPM wants RGB. */
               fputc(row[x * 4 + 2], fp);
               fputc(row[x * 4 + 1], fp);
               fputc(row[x * 4 + 0], fp);
            }
         }
         fclose(fp);
      }
      vkUnmapMemory(g_iface->device, d->memory);
   }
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

/* One queue round-trip, used at the point where the renderer recycles state it
   wrote while recording the previous field: its command pool, descriptor sets,
   uniform buffers and the CPU staging buffers.  Under a libretro front end the
   core has no fence for the frame it handed over (RetroArch's
   wait_sync_index() is a no-op and its own fences are three frames deep), and
   the emulation thread may already be inside the next field, so the only
   proof that the previous field's GPU work is done is draining the queue.
   Called from Vdp1Renderer::drawStart(), before it resets its pool. */
extern "C" void yabLibretroVkQueueWaitIdle(void)
{
   if (g_iface == NULL || g_iface->queue == VK_NULL_HANDLE)
      return;
   if (g_iface->lock_queue)
      g_iface->lock_queue(g_iface->handle);
   vkQueueWaitIdle(g_iface->queue);
   if (g_iface->unlock_queue)
      g_iface->unlock_queue(g_iface->handle);
}

/* The field's command buffer, remembered from Vdp2DrawEnd and handed over at the
   present point. */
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

   Two submission models, picked by what the front end offers:

   - set_command_buffers (what the libretro Vulkan reference core does): the
     front end submits this command buffer in its own submission, right before
     it samples the image, so ordering between our rendering and its read comes
     for free, no queue lock is needed and its own fences pace the ring.  The
     core must NOT submit the buffer itself in this model.

   - otherwise the core submits, under the queue lock, and waits the slot's
     fence when that slot comes round again (Window::BeginRender).  That fence
     is the only proof the previous submission finished: the front end's
     wait_sync_index() is a no-op in RetroArch. */
extern "C" int yabLibretroVkPresentFrame(void)
{
   VkSubmitInfo submit;
   VkResult res;
   VkCommandBuffer cmd;
   unsigned slot;

   if (!g_pending_valid || g_iface == NULL || g_iface->set_image == NULL)
      return -1;
   cmd  = g_pending_cmd;
   slot = g_pending_slot;
   g_pending_valid = false;

   /* The slot's own record, not a stack copy: the front end may keep the pointer
      past this call (see g_slot_image). */
   g_iface->set_image(g_iface->handle, &g_slot_image[slot], 0, NULL,
                      g_iface->queue_index);

   if (g_iface->set_command_buffers != NULL) {
      g_iface->set_command_buffers(g_iface->handle, 1, &cmd);
      return 0;
   }

   memset(&submit, 0, sizeof(submit));
   submit.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount = 1;
   submit.pCommandBuffers    = &cmd;
   res = yabLibretroVkQueueSubmit(g_iface->queue, 1, &submit, g_slot_fence[slot]);
   if (res != VK_SUCCESS) {
      LOG_WARN("vkr: vkQueueSubmit failed (%d)", (int)res);
      return -1;
   }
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
   _depth_stencil_format      = VK_FORMAT_D32_SFLOAT_S8_UINT;
   g_width  = size_x;
   g_height = size_y;
   g_up     = false;
}

Window::~Window()
{
   Close();
}

void Window::Close()
{
   if (!g_up)
      return;
   /* The images are handed to the front end through set_image; until the device
      is idle it may still be reading any of them (and our own submit may still
      be running), so nothing here may be destroyed before this wait. */
   yabLibretroVkDeviceWaitIdle(g_iface->device);
   for (uint32_t i = 0; i < g_slot_count; i++)
      destroy_slot(&g_slot[i]);
   if (_render_pass != VK_NULL_HANDLE)
      vkDestroyRenderPass(g_iface->device, _render_pass, NULL);
   _render_pass = VK_NULL_HANDLE;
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
      if (!create_slot(i, _render_pass))
         break;
      _swapchain_images[i] = g_slot[i].image;
   }
   _depth_stencil_image_view  = g_slot[g_slot_current < g_slot_count ? g_slot_current : 0].depth_view;
   _active_swapchain_image_id = g_slot_current < g_slot_count ? g_slot_current : 0;
}

int Window::BeginRender()
{
   /* A dump recorded into last frame's command buffer is complete once that
      frame is; the wait is what makes the copy readable, and it only happens
      while the knob is on. */
   if (dump_needs_flush()) {
      /* Deliberately without the front end's queue lock: this is a debug knob,
         it runs between frames while the front end may be inside its own
         present, and taking that lock here parks the front end (RetroArch stops
         the whole loop with the core waiting in lock_queue -- measured as
         fps 61 -> 0 until the run was killed).  Nothing of the frame contract
         depends on the readback. */
      vkDeviceWaitIdle(g_iface->device);
      dump_flush();
   }

   /* libretro_vulkan.h: if get_sync_index_mask() changes, the front end has
      torn its swapchain down and "it is safe to assume that the device is
      completely idle and all synchronization objects can be deleted right
      away".  That is the one case besides Close() where the images can go. */
   if (g_up) {
      uint32_t mask = g_iface->get_sync_index_mask(g_iface->handle);
      if (mask != g_slot_mask) {
         for (uint32_t i = 0; i < g_slot_count; i++)
            destroy_slot(&g_slot[i]);
         for (uint32_t i = 0; i < g_slot_count; i++)
            if (g_slot_fence[i] != VK_NULL_HANDLE)
               vkDestroyFence(g_iface->device, g_slot_fence[i], NULL);
         memset(g_slot_fence, 0, sizeof(g_slot_fence));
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

      if (_render_pass == VK_NULL_HANDLE) {
         _render_pass = make_window_pass(_depth_stencil_format);
         if (_render_pass == VK_NULL_HANDLE) {
            LOG_WARN("vkr: window render pass failed");
            return -1;
         }
      }

      for (uint32_t i = 0; i < g_slot_count; i++)
         if (!create_slot(i, _render_pass))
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
      /* Only the fallback model needs them, but creating them here keeps the
         per-slot pairing obvious. */
      g_own_submit = (g_iface->set_command_buffers == NULL);
      if (g_own_submit) {
         for (uint32_t i = 0; i < g_slot_count; i++) {
            VkFenceCreateInfo fci;
            memset(&fci, 0, sizeof(fci));
            fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            /* Signalled: the first time a slot is handed out there is nothing to
               wait for, and BeginRender resets it right after the wait. */
            fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            vkCreateFence(g_iface->device, &fci, NULL, &g_slot_fence[i]);
         }
      }
      g_up = true;
      _render_pass_keep = _render_pass;
      LOG_INFO("vkr: %u sync slot(s), %s", g_slot_count,
               g_own_submit ? "this core submits the frame (queue lock + per-slot fence)"
                            : "the front end submits it (set_command_buffers)");
   }

   /* One answer per frame: the front end may answer differently per call. */
   g_slot_current = g_iface->get_sync_index(g_iface->handle);
   if (g_slot_current >= g_slot_count)
      g_slot_current = 0;
   /* Ask the front end first; RetroArch's implementation is a no-op ("already
      waited in gfx_ctx_swap_buffers") but this is where the contract puts it. */
   if (g_iface->wait_sync_index)
      g_iface->wait_sync_index(g_iface->handle);
   /* When this core submits its own frame command buffer, the only proof that
      the previous submission using this slot has finished is its own fence --
      and that is exactly what makes re-recording the slot's command buffer
      legal.  In the set_command_buffers model the front end owns the
      submission and its acquire paces us instead. */
   if (g_own_submit && g_slot_fence[g_slot_current] != VK_NULL_HANDLE) {
      vkWaitForFences(g_iface->device, 1, &g_slot_fence[g_slot_current], VK_TRUE,
                      UINT64_MAX);
      vkResetFences(g_iface->device, 1, &g_slot_fence[g_slot_current]);
   }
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
   if (_render_pass == VK_NULL_HANDLE)
      _render_pass = make_window_pass(_depth_stencil_format);
   return _render_pass;
}
VkRenderPass Window::GetVulkanKeepRenderPass()  { return _render_pass; }
VkExtent2D Window::GetVulkanSurfaceSize()
{
   VkExtent2D e;
   e.width  = g_width;
   e.height = g_height;
   return e;
}
VkFramebuffer Window::GetVulkanActiveFramebuffer()
{
   return g_slot[g_slot_current].framebuffer;
}

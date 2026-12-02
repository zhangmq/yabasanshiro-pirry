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

#include <string.h>
#include <vector>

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
   VkImageView    depth_view;
   VkImage        depth;
   VkDeviceMemory depth_memory;
   VkFramebuffer  framebuffer;
};

Slot g_slot[8];
uint32_t g_slot_count;
uint32_t g_slot_current;
bool g_up;
uint32_t g_width, g_height;

VkFormat color_format(void)
{
   /* What set_image hands to the front end: one of the formats
      libretro_vulkan.h allows, and what the render pass below uses. */
   return VK_FORMAT_B8G8R8A8_UNORM;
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
   memset(s, 0, sizeof(*s));
}

bool make_image(VkFormat format, VkImageUsageFlags usage, Slot *s, VkImage *image,
                VkDeviceMemory *memory, VkImageView *view, VkImageAspectFlags aspect)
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

} /* namespace */

/* Called by libretro.c once RETRO_HW_RENDER has been negotiated. */
extern "C" void yabLibretroVkSetInterface(void *iface)
{
   g_iface = (retro_hw_render_interface_vulkan *)iface;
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

/* The bootstrap: mirror what the standalone entry point does (open the window,
   hand the renderer to VIDVulkan, let it initialise) with the front end's
   device.  Called by libretro.c after SET_HW_RENDER. */
extern "C" int yabLibretroVkStartRenderer(unsigned width, unsigned height)
{
   static Renderer *renderer;
   int rtn;

   if (g_iface == NULL)
      return -1;
   if (renderer == NULL)
      renderer = new Renderer();
   renderer->OpenWindow(width, height, "yabause libretro", NULL);
   VIDVulkan::getInstance()->setRenderer(renderer);
   rtn = VIDVulkan::getInstance()->init();
   if (rtn != 0) {
      LOG_WARN("vkr: VIDVulkan::init failed (%d)", rtn);
      return rtn;
   }
   return 0;
}

extern "C" int yabLibretroVkUp(void)
{
   return g_iface != NULL && g_up ? 1 : 0;
}

/* Submit this field's command buffer on the front end's queue and hand the
   image over.  Called from VIDVulkan::Vdp2DrawEnd in place of the standalone
   swapchain present. */
extern "C" int yabLibretroVkSubmitAndPresent(VkCommandBuffer cmd)
{
   VkSubmitInfo submit;
   VkResult res;
   retro_vulkan_image image;

   if (g_iface == NULL || cmd == VK_NULL_HANDLE)
      return -1;
   memset(&submit, 0, sizeof(submit));
   submit.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount = 1;
   submit.pCommandBuffers    = &cmd;

   /* The front end shares the queue; libretro_vulkan.h requires the lock. */
   if (g_iface->lock_queue)
      g_iface->lock_queue(g_iface->handle);
   res = vkQueueSubmit(g_iface->queue, 1, &submit, VK_NULL_HANDLE);
   if (g_iface->unlock_queue)
      g_iface->unlock_queue(g_iface->handle);
   if (res != VK_SUCCESS) {
      LOG_WARN("vkr: vkQueueSubmit failed (%d)", (int)res);
      return -1;
   }

   memset(&image, 0, sizeof(image));
   image.image_view       = g_slot[g_slot_current].view;
   image.image_layout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   image.create_info.sType       = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   image.create_info.viewType    = VK_IMAGE_VIEW_TYPE_2D;
   image.create_info.format      = color_format();
   image.create_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   image.create_info.subresourceRange.levelCount = 1;
   image.create_info.subresourceRange.layerCount = 1;
   g_iface->set_image(g_iface->handle, &image, 0, NULL, g_iface->queue_index);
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
   vkDeviceWaitIdle(g_iface->device);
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
   (void)width;
   (void)height;
   /* A resolution change recreates every image; the renderer calls this at the
      top of a frame (see VIDVulkan::Vdp2DrawStart). */
   if (g_up)
      Close();
}

int Window::BeginRender()
{
   if (!g_up) {
      /* First frame, or after a resize: build the render pass and one image set
         per sync index the front end gave us. */
      VkAttachmentDescription attachments[2];
      VkAttachmentReference color_ref, depth_ref;
      VkSubpassDescription subpass;
      VkSubpassDependency dep;
      VkRenderPassCreateInfo pass_info;
      uint32_t mask = g_iface->get_sync_index_mask(g_iface->handle);

      g_slot_count = 0;
      while (g_slot_count < 8 && (mask & (1u << g_slot_count)))
         g_slot_count++;
      if (g_slot_count == 0)
         g_slot_count = 1;

      memset(attachments, 0, sizeof(attachments));
      attachments[0].format        = color_format();
      attachments[0].samples       = VK_SAMPLE_COUNT_1_BIT;
      attachments[0].loadOp        = VK_ATTACHMENT_LOAD_OP_CLEAR;
      attachments[0].storeOp       = VK_ATTACHMENT_STORE_OP_STORE;
      attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      attachments[0].finalLayout   = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      attachments[1].format        = _depth_stencil_format;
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
      if (vkCreateRenderPass(g_iface->device, &pass_info, NULL, &_render_pass) != VK_SUCCESS) {
         LOG_WARN("vkr: window render pass failed");
         return -1;
      }

      for (uint32_t i = 0; i < g_slot_count; i++) {
         VkFramebufferCreateInfo fb;
         VkImageView views[2];
         Slot *s = &g_slot[i];
         memset(s, 0, sizeof(*s));
         if (!make_image(color_format(),
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                         VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                         s, &s->image, &s->memory, &s->view, VK_IMAGE_ASPECT_COLOR_BIT) ||
             !make_image(_depth_stencil_format,
                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                         s, &s->depth, &s->depth_memory, &s->depth_view,
                         VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) {
            LOG_WARN("vkr: window image %u failed", i);
            return -1;
         }
         views[0] = s->view;
         views[1] = s->depth_view;
         memset(&fb, 0, sizeof(fb));
         fb.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
         fb.renderPass      = _render_pass;
         fb.attachmentCount = 2;
         fb.pAttachments    = views;
         fb.width           = g_width;
         fb.height          = g_height;
         fb.layers          = 1;
         if (vkCreateFramebuffer(g_iface->device, &fb, NULL, &s->framebuffer) != VK_SUCCESS) {
            LOG_WARN("vkr: window framebuffer %u failed", i);
            return -1;
         }
      }
      _swapchain_image_count = g_slot_count;
      g_up = true;
      _render_pass_keep = _render_pass;
   }

   /* One answer per frame: the front end may answer differently per call. */
   g_slot_current = g_iface->get_sync_index(g_iface->handle);
   if (g_slot_current >= g_slot_count)
      g_slot_current = 0;
   /* The image of that slot may still be read by the front end. */
   if (g_iface->wait_sync_index)
      g_iface->wait_sync_index(g_iface->handle);
   _active_swapchain_image_id = g_slot_current;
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
      field, and builds its pipelines against it.  Build the pass and the images
      on that first ask, so a pipeline never sees VK_NULL_HANDLE. */
   if (_render_pass == VK_NULL_HANDLE)
      BeginRender();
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

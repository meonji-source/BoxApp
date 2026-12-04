"""Makes Turnip's Wayland window system code draw straight into buffers the compositor allocates.

Box's compositor (wayland/protocol/box-buffers-v1.xml) allocates Android hardware buffers and shares them as dma-bufs.
With this patch, when the compositor offers that protocol (and Vulkan runs in its shared-memory mode, as Box sets
up), the swapchain's copy buffer is not host memory that the CPU later copies out: it is the compositor's buffer,
imported as a dma-buf. The GPU copies the finished frame into it once and the compositor samples it in place.
Without the protocol, or with BOX_WSI_NOHW=1 in the environment, nothing changes.
Usage: python3 apply_wsi.py /path/to/mesa-source
"""
import shutil, sys, os

root = sys.argv[1]
wsi = root + "/src/vulkan/wsi/"
here = os.path.dirname(os.path.abspath(__file__))
shutil.copy(here + "/../../wayland/protocol/box-buffers-v1.xml", wsi + "box-buffers-v1.xml")

def patch(name, pairs):
    s = open(wsi + name).read()
    for old, new in pairs:
        assert s.count(old) == 1, f"{name}: expected exactly one match for:\n{old}"
        s = s.replace(old, new)
    open(wsi + name, "w").write(s)

patch("meson.build", [(
    "  files_vulkan_wsi += wp_files['color-management-v1']\n",
    "  files_vulkan_wsi += wp_files['color-management-v1']\n"
    "  files_vulkan_wsi += mod_wl.scan_xml(files('box-buffers-v1.xml'), include_core_only : false)\n")])

patch("wsi_common_private.h", [
    ("   struct wsi_base_image_params base;\n\n   uint8_t *(*alloc_shm)(struct wsi_image *image, unsigned size);\n};",
     "   struct wsi_base_image_params base;\n\n   uint8_t *(*alloc_shm)(struct wsi_image *image, unsigned size);\n\n"
     "   /* Box: returns a dma-buf fd of at least `size` bytes to use as the copy buffer (ownership passes to Vulkan), or -1. */\n"
     "   int (*alloc_dmabuf)(struct wsi_image *image, unsigned size);\n   /* Box: row size in bytes the dma-buf buffers have (0: choose our own) */\n   uint32_t linear_stride;\n};"),
    ("   uint8_t *(*alloc_shm)(struct wsi_image *image, unsigned size);\n\n   VkResult (*create_mem)",
     "   uint8_t *(*alloc_shm)(struct wsi_image *image, unsigned size);\n   int (*alloc_dmabuf)(struct wsi_image *image, unsigned size);\n\n   VkResult (*create_mem)"),
])

patch("wsi_common.c", [
    ("   void *sw_host_ptr = NULL;\n   if (info->alloc_shm)\n      sw_host_ptr = info->alloc_shm(image, info->linear_size);\n\n   VkExportMemoryAllocateInfo memory_export_info;\n   VkImportMemoryHostPointerInfoEXT host_ptr_info;\n   if (sw_host_ptr != NULL) {",
     "   void *sw_host_ptr = NULL;\n   if (info->alloc_shm)\n      sw_host_ptr = info->alloc_shm(image, info->linear_size);\n\n"
     "   int box_fd = -1;\n   if (info->alloc_dmabuf) {\n      box_fd = info->alloc_dmabuf(image, info->linear_size);\n      if (box_fd < 0)\n         return VK_ERROR_OUT_OF_DEVICE_MEMORY;\n   }\n\n"
     "   VkExportMemoryAllocateInfo memory_export_info;\n   VkImportMemoryHostPointerInfoEXT host_ptr_info;\n   VkImportMemoryFdInfoKHR box_import_info;\n"
     "   if (box_fd >= 0) {\n      image->blit.to_foreign_queue = true;\n      box_import_info = (VkImportMemoryFdInfoKHR) {\n"
     "         .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,\n         .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,\n         .fd = box_fd,\n      };\n"
     "      __vk_append_struct(&buf_mem_info, &box_import_info);\n   } else if (sw_host_ptr != NULL) {"),
    ("   VkExternalMemoryHandleTypeFlags handle_types = 0;\n   if (params->alloc_shm && chain->blit.type != WSI_SWAPCHAIN_NO_BLIT)\n      handle_types = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;\n",
     "   VkExternalMemoryHandleTypeFlags handle_types = 0;\n   if (params->alloc_shm && chain->blit.type != WSI_SWAPCHAIN_NO_BLIT)\n      handle_types = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;\n"
     "   if (params->alloc_dmabuf && chain->blit.type != WSI_SWAPCHAIN_NO_BLIT)\n      handle_types = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;\n"),
    ("      info->select_blit_dst_memory_type = wsi_select_host_memory_type;\n      info->select_image_memory_type = wsi_select_device_memory_type;\n      info->create_mem = wsi_create_cpu_buffer_image_mem;\n",
     "      if (params->alloc_dmabuf && params->linear_stride) {\n         info->linear_stride = params->linear_stride;\n"
     "         info->linear_size = (uint64_t)info->linear_stride * pCreateInfo->imageExtent.height;\n      }\n\n"
     "      info->select_blit_dst_memory_type = wsi_select_host_memory_type;\n      info->select_image_memory_type = wsi_select_device_memory_type;\n      info->create_mem = wsi_create_cpu_buffer_image_mem;\n"),
    ("   info->alloc_shm = params->alloc_shm;\n\n   return VK_SUCCESS;",
     "   info->alloc_shm = params->alloc_shm;\n   info->alloc_dmabuf = params->alloc_dmabuf;\n\n   return VK_SUCCESS;"),
])

patch("wsi_common_wayland.c", [
    ('#include "linux-dmabuf-unstable-v1-client-protocol.h"\n',
     '#include "linux-dmabuf-unstable-v1-client-protocol.h"\n#include "box-buffers-v1-client-protocol.h"\n'),
    ("   struct wl_shm *wl_shm;\n   struct zwp_linux_dmabuf_v1 *wl_dmabuf;\n",
     "   struct wl_shm *wl_shm;\n   /* Box: window buffers allocated by the compositor */\n   struct box_buffers_v1 *box_buffers;\n   int box_fd;\n   int box_stride;\n   struct zwp_linux_dmabuf_v1 *wl_dmabuf;\n"),
    ("   int shm_fd;\n   void *shm_ptr;\n   unsigned shm_size;\n\n   struct wp_linux_drm_syncobj_timeline_v1 *wl_syncobj_timeline[WSI_ES_COUNT];\n};",
     "   int shm_fd;\n   void *shm_ptr;\n   unsigned shm_size;\n   struct wl_buffer *box_buffer;\n   struct wsi_wl_swapchain *chain;\n\n   struct wp_linux_drm_syncobj_timeline_v1 *wl_syncobj_timeline[WSI_ES_COUNT];\n};"),
    ("   WSI_WL_BUFFER_SHM_MEMCPY,\n};", "   WSI_WL_BUFFER_SHM_MEMCPY,\n   WSI_WL_BUFFER_BOX,\n};"),
    ("static const struct wl_shm_listener shm_listener = {\n   .format = shm_handle_format\n};\n",
     "static const struct wl_shm_listener shm_listener = {\n   .format = shm_handle_format\n};\n\n"
     "static void\nbox_handle_stride(void *data, struct box_buffers_v1 *box, int32_t width, int32_t height, int32_t bytes)\n{\n"
     "   struct wsi_wl_display *display = data;\n   display->box_stride = bytes;\n}\n\n"
     "static void\nbox_handle_buffer_fd(void *data, struct box_buffers_v1 *box, struct wl_buffer *buffer, int32_t fd,\n                     int32_t stride, int32_t size)\n{\n"
     "   struct wsi_wl_display *display = data;\n   if (display->box_fd >= 0)\n      close(display->box_fd);\n   display->box_fd = fd;\n   display->box_stride = stride;\n}\n\n"
     "static const struct box_buffers_v1_listener box_listener = {\n   .stride = box_handle_stride,\n   .buffer_fd = box_handle_buffer_fd,\n};\n"),
    ("         wl_shm_add_listener(display->wl_shm, &shm_listener, display);\n      }\n",
     "         wl_shm_add_listener(display->wl_shm, &shm_listener, display);\n      } else if (strcmp(interface, box_buffers_v1_interface.name) == 0 && !getenv(\"BOX_WSI_NOHW\")) {\n"
     "         display->box_fd = -1;\n         display->box_buffers = wl_registry_bind(registry, name, &box_buffers_v1_interface, 1);\n"
     "         box_buffers_v1_add_listener(display->box_buffers, &box_listener, display);\n      }\n"),
    ("   if (display->wl_shm)\n      wl_shm_destroy(display->wl_shm);\n",
     "   if (display->box_buffers)\n      box_buffers_v1_destroy(display->box_buffers);\n   if (display->wl_shm)\n      wl_shm_destroy(display->wl_shm);\n"),
    ("static VkResult\nwsi_wl_image_init(struct wsi_wl_swapchain *chain,",
     "/* Box: row size in bytes of the compositor's buffers of this size, 0 if it cannot make them. */\nstatic int\n"
     "wsi_wl_box_stride(struct wsi_wl_display *display, int width, int height)\n{\n   display->box_stride = 0;\n"
     "   box_buffers_v1_get_stride(display->box_buffers, width, height);\n   wl_display_roundtrip_queue(display->wl_display, display->queue);\n   return display->box_stride;\n}\n\n"
     "/* Box: asks the compositor for a buffer and returns its dma-buf fd (the wl_buffer is kept in the image). */\nstatic int\n"
     "wsi_wl_alloc_image_box(struct wsi_image *imagew, unsigned size)\n{\n   struct wsi_wl_image *image = (struct wsi_wl_image *)imagew;\n"
     "   struct wsi_wl_swapchain *chain = image->chain;\n   struct wsi_wl_display *display = chain->wsi_wl_surface->display;\n\n"
     "   display->box_fd = -1;\n   image->box_buffer = box_buffers_v1_create_buffer(display->box_buffers, chain->extent.width,\n"
     "                                                    chain->extent.height, chain->shm_format);\n"
     "   if (!image->box_buffer)\n      return -1;\n   wl_display_roundtrip_queue(display->wl_display, display->queue);\n"
     "   int fd = display->box_fd;\n   display->box_fd = -1;\n   return fd;\n}\n\n"
     "static VkResult\nwsi_wl_image_init(struct wsi_wl_swapchain *chain,"),
    ("   VkResult result;\n\n   result = wsi_create_image(&chain->base, &chain->base.image_info,\n                             &image->base);",
     "   VkResult result;\n\n   image->chain = chain;\n   image->box_buffer = NULL;\n   result = wsi_create_image(&chain->base, &chain->base.image_info,\n                             &image->base);"),
    ("   case WSI_WL_BUFFER_NATIVE: {\n      assert(display->wl_dmabuf);\n",
     "   case WSI_WL_BUFFER_BOX:\n      loader_wayland_wrap_buffer(&image->wayland_buffer, image->box_buffer);\n      break;\n\n   case WSI_WL_BUFFER_NATIVE: {\n      assert(display->wl_dmabuf);\n"),
    ("      if (wsi_device->has_import_memory_host &&\n          !(WSI_DEBUG & WSI_DEBUG_NOSHM)) {",
     "      int box_stride = 0;\n      if (wsi_wl_surface->display->box_buffers)\n         box_stride = wsi_wl_box_stride(wsi_wl_surface->display, pCreateInfo->imageExtent.width,\n                                        pCreateInfo->imageExtent.height);\n"
     "      if (box_stride > 0) {\n         fprintf(stderr, \"box: window buffers shared with the compositor (zero-copy, row %d bytes)\\n\", box_stride);\n         buffer_type = WSI_WL_BUFFER_BOX;\n         cpu_image_params.alloc_dmabuf = wsi_wl_alloc_image_box;\n         cpu_image_params.linear_stride = box_stride;\n"
     "      } else if (wsi_device->has_import_memory_host &&\n          !(WSI_DEBUG & WSI_DEBUG_NOSHM)) {"),
])
print("patched", root)

/* Can Zink's OpenGL draw into a dma-buf that someone else allocated? A desktop compositor (KWin, Mutter, ...)
 * renders into buffers like this and hands them to the host compositor. The buffer is allocated through Vulkan
 * (Turnip can export dma-bufs), imported into EGL as an image, drawn into with OpenGL ES, and read back by
 * mapping the Vulkan memory. Each step prints ok or FAIL, so the first FAIL says where the chain breaks. */
#include <vulkan/vulkan.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define W 256
#define H 256
#define DRM_FORMAT_ABGR8888 0x34324241u /* bytes R,G,B,A in memory */
#define DRM_FORMAT_MOD_LINEAR 0ull

#define VK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { printf("FAIL %s = %d\n", #x, r_); return 1; } } while (0)

static int has(const char *list, const char *name) { return list && strstr(list, name) != NULL; }

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);

    /* 1. A linear buffer from Vulkan, exported as a dma-buf. */
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    VkInstance inst; VK(vkCreateInstance(&ici, 0, &inst));
    uint32_t n = 1; VkPhysicalDevice pd; vkEnumeratePhysicalDevices(inst, &n, &pd);
    if (!n) { printf("FAIL no Vulkan device\n"); return 1; }
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pd, &pp);
    printf("Vulkan device: %s\n", pp.deviceName);
    uint32_t ne = 0; vkEnumerateDeviceExtensionProperties(pd, 0, &ne, 0);
    VkExtensionProperties *ex = calloc(ne, sizeof *ex); vkEnumerateDeviceExtensionProperties(pd, 0, &ne, ex);
    const char *want[] = { "VK_EXT_external_memory_dma_buf", "VK_EXT_image_drm_format_modifier", "VK_EXT_physical_device_drm",
                           "VK_KHR_external_memory_fd", "VK_KHR_external_semaphore_fd", "VK_EXT_queue_family_foreign" };
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        int found = 0; for (uint32_t j = 0; j < ne; j++) if (!strcmp(ex[j].extensionName, want[i])) found = 1;
        printf("  %-36s %s\n", want[i], found ? "yes" : "no");
    }
    const char *dext[] = { "VK_KHR_external_memory", "VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf" };
    float prio = 1; VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, 0, 0, 1, &qi, 0, 0, 3, dext };
    VkDevice dev; VK(vkCreateDevice(pd, &dci, 0, &dev));
    PFN_vkGetMemoryFdKHR getfd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(dev, "vkGetMemoryFdKHR");

    VkExternalMemoryBufferCreateInfo exb = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, 0, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    uint32_t pitch = W * 4;
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &exb, 0, (VkDeviceSize)pitch * H,
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE };
    VkBuffer buf; VK(vkCreateBuffer(dev, &bci, 0, &buf));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, buf, &mr);
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    int mt = -1;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) { mt = i; break; }
    if (mt < 0) { printf("FAIL no host-visible memory type\n"); return 1; }
    VkExportMemoryAllocateInfo ea = { VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, 0, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ea, mr.size, mt };
    VkDeviceMemory mem; VK(vkAllocateMemory(dev, &ai, 0, &mem));
    VK(vkBindBufferMemory(dev, buf, mem, 0));
    VkMemoryGetFdInfoKHR gi = { VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, 0, mem, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    int fd = -1; VK(getfd(dev, &gi, &fd));
    unsigned char *px; VK(vkMapMemory(dev, mem, 0, mr.size, 0, (void **)&px));
    memset(px, 0x55, (size_t)pitch * H);
    printf("1 dma-buf from Vulkan: ok (fd %d, %u bytes)\n", fd, (unsigned)mr.size);

    /* 2. An OpenGL ES context on Zink, and which dma-buf extensions it offers. */
    PFNEGLGETPLATFORMDISPLAYEXTPROC getDisplay = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay dpy = getDisplay ? getDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL) : EGL_NO_DISPLAY;
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, NULL, NULL)) { printf("FAIL EGL display (0x%x)\n", eglGetError()); return 1; }
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ca);
    if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) { printf("FAIL EGL context (0x%x)\n", eglGetError()); return 1; }
    printf("2 OpenGL renderer: %s\n", glGetString(GL_RENDERER));
    const char *ee = eglQueryString(dpy, EGL_EXTENSIONS);
    const char *eext[] = { "EGL_EXT_image_dma_buf_import", "EGL_EXT_image_dma_buf_import_modifiers", "EGL_MESA_image_dma_buf_export",
                           "EGL_KHR_image_base", "EGL_ANDROID_native_fence_sync", "EGL_KHR_fence_sync", "EGL_EXT_device_drm", "EGL_MESA_drm_image" };
    for (unsigned i = 0; i < sizeof eext / sizeof *eext; i++) printf("  %-40s %s\n", eext[i], has(ee, eext[i]) ? "yes" : "no");
    const char *ge = (const char *)glGetString(GL_EXTENSIONS);
    printf("  %-40s %s\n", "GL_OES_EGL_image", has(ge, "GL_OES_EGL_image") ? "yes" : "no");
    printf("  %-40s %s\n", "GL_OES_EGL_image_external", has(ge, "GL_OES_EGL_image_external") ? "yes" : "no");

    /* 3. Import the dma-buf as an EGL image. */
    PFNEGLCREATEIMAGEKHRPROC createImage = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC toTexture = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC toRenderbuffer =
        (PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC)eglGetProcAddress("glEGLImageTargetRenderbufferStorageOES");
    if (!createImage || !toTexture) { printf("FAIL EGL image entry points missing\n"); return 1; }
    EGLImageKHR img = EGL_NO_IMAGE_KHR;
    for (int mod = 0; mod < 2 && img == EGL_NO_IMAGE_KHR; mod++) {
        EGLint a[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_LINUX_DRM_FOURCC_EXT, (EGLint)DRM_FORMAT_ABGR8888,
            EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0, EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)pitch,
            EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, 0, EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, 0, EGL_NONE };
        if (!mod) { a[12] = EGL_NONE; } /* first try: no modifier given */
        img = createImage(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a);
        printf("3 import as EGL image (%s): %s (EGL 0x%x)\n", mod ? "linear modifier" : "no modifier", img != EGL_NO_IMAGE_KHR ? "ok" : "FAIL", eglGetError());
    }
    if (img == EGL_NO_IMAGE_KHR) { printf("stopped: Zink cannot import this dma-buf\n"); return 2; }

    /* 4. Draw into it. */
    GLuint fbo, tex, rb;
    glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    int how = 0;
    glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
    toTexture(GL_TEXTURE_2D, img);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    printf("4 framebuffer on the image as a texture: %s (0x%x, GL 0x%x)\n", st == GL_FRAMEBUFFER_COMPLETE ? "ok" : "FAIL", st, glGetError());
    if (st != GL_FRAMEBUFFER_COMPLETE && toRenderbuffer) {
        glGenRenderbuffers(1, &rb); glBindRenderbuffer(GL_RENDERBUFFER, rb);
        toRenderbuffer(GL_RENDERBUFFER, img);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
        st = glCheckFramebufferStatus(GL_FRAMEBUFFER); how = 1;
        printf("  as a renderbuffer: %s (0x%x, GL 0x%x)\n", st == GL_FRAMEBUFFER_COMPLETE ? "ok" : "FAIL", st, glGetError());
    }
    if (st != GL_FRAMEBUFFER_COMPLETE) { printf("stopped: the imported buffer cannot be drawn into\n"); return 3; }
    glViewport(0, 0, W, H);
    glClearColor(0, 1, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    glFinish();
    printf("  drawing: GL error 0x%x (%s)\n", glGetError(), how ? "renderbuffer" : "texture");

    /* 5. Did the pixels land in the shared memory? */
    unsigned char p0[4] = { px[0], px[1], px[2], px[3] };
    unsigned char pm[4]; size_t mid = ((size_t)(H / 2) * pitch) + (W / 2) * 4; memcpy(pm, px + mid, 4);
    printf("5 pixels seen through Vulkan: first %02x %02x %02x %02x, middle %02x %02x %02x %02x\n", p0[0], p0[1], p0[2], p0[3], pm[0], pm[1], pm[2], pm[3]);
    if (pm[0] == 0 && pm[1] == 0xff && pm[2] == 0 && pm[3] == 0xff) { printf("dma-buf OpenGL rendering: PASS\n"); return 0; }
    if (pm[0] == 0x55) { printf("dma-buf OpenGL rendering: FAIL (buffer untouched: the GPU drew somewhere else)\n"); return 4; }
    printf("dma-buf OpenGL rendering: FAIL (unexpected pixels)\n");
    return 5;
}

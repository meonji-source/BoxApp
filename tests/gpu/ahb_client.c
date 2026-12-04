/* Guest side of the zero-copy test: receive the hardware buffer from Android as a dma-buf, import it into Turnip,
 * draw into it with the GPU. */
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

struct info { int w, h, stride; };
#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { printf("FAIL %s = %d\n", #x, r_); return 1; } } while (0)

static int recv_fds(int s, int *fds, int max) {
    int nf = 0;
    for (int first = 1;; first = 0) {
        char data[512]; struct iovec iov = { data, sizeof data };
        char ctl[CMSG_SPACE(sizeof(int) * 16)];
        struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = ctl, .msg_controllen = sizeof ctl };
        ssize_t n = recvmsg(s, &m, first ? 0 : MSG_DONTWAIT);
        if (n <= 0) break;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                int k = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                for (int i = 0; i < k && nf < max; i++) fds[nf++] = ((int *)CMSG_DATA(c))[i];
            }
    }
    return nf;
}

int main(int argc, char **argv) {
    setvbuf(stdout, 0, _IOLBF, 0);
    const char *path = argc > 1 ? argv[1] : "/dev/shm/ahb.sock";
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX }; strncpy(a.sun_path, path, sizeof a.sun_path - 1);
    if (connect(s, (struct sockaddr *)&a, sizeof a)) { perror("connect"); return 1; }
    struct info in = { 0 };
    for (size_t got = 0; got < sizeof in;) { ssize_t k = read(s, (char *)&in + got, sizeof in - got); if (k <= 0) return 1; got += k; }
    int fds[16]; int nf = recv_fds(s, fds, 16);
    printf("received %d fd(s), buffer %dx%d stride %d pixels\n", nf, in.w, in.h, in.stride);
    if (nf < 1) return 1;
    int fd = fds[0];
    off_t sz = lseek(fd, 0, SEEK_END); lseek(fd, 0, SEEK_SET);
    printf("first fd is %lld bytes\n", (long long)sz);

    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    VkInstance inst; CK(vkCreateInstance(&ici, 0, &inst));
    uint32_t n = 1; VkPhysicalDevice pd; vkEnumeratePhysicalDevices(inst, &n, &pd);
    const char *ext[] = { "VK_KHR_external_memory", "VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf", "VK_EXT_image_drm_format_modifier",
        "VK_KHR_image_format_list", "VK_KHR_bind_memory2", "VK_KHR_sampler_ycbcr_conversion", "VK_KHR_maintenance1", "VK_KHR_get_memory_requirements2" };
    uint32_t nx = sizeof ext / sizeof *ext;
    /* Only ask for what the device lists (the rest are core in 1.1+). */
    uint32_t ne = 0; vkEnumerateDeviceExtensionProperties(pd, 0, &ne, 0);
    VkExtensionProperties *have = malloc(ne * sizeof *have); vkEnumerateDeviceExtensionProperties(pd, 0, &ne, have);
    const char *use[16]; uint32_t nu = 0;
    for (uint32_t i = 0; i < nx; i++) for (uint32_t k = 0; k < ne; k++) if (!strcmp(ext[i], have[k].extensionName)) { use[nu++] = ext[i]; break; }
    float prio = 1; VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, 0, 0, 1, &qi, 0, 0, nu, use };
    VkDevice dev; CK(vkCreateDevice(pd, &dci, 0, &dev));
    PFN_vkGetMemoryFdPropertiesKHR fdprops = (void *)vkGetDeviceProcAddr(dev, "vkGetMemoryFdPropertiesKHR");

    VkSubresourceLayout pl = { .offset = 0, .rowPitch = (VkDeviceSize)in.stride * 4 };
    VkImageDrmFormatModifierExplicitCreateInfoEXT mod = { VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT, 0, 0 /* LINEAR */, 1, &pl };
    VkExternalMemoryImageCreateInfo ex = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, &mod, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    VkImageCreateInfo ic = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ex, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, { in.w, in.h, 1 }, 1, 1,
        VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_SHARING_MODE_EXCLUSIVE };
    VkImage img; VkResult r = vkCreateImage(dev, &ic, 0, &img);
    printf("image with explicit pitch %d: %s (%d)\n", in.stride * 4, r == VK_SUCCESS ? "ok" : "FAIL", r);
    if (r) return 1;
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, img, &mr);
    VkMemoryFdPropertiesKHR fp = { VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR };
    CK(fdprops(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &fp));
    uint32_t bits = mr.memoryTypeBits & fp.memoryTypeBits; int mt = bits ? __builtin_ctz(bits) : -1;
    printf("image needs %llu bytes; memory type %d\n", (unsigned long long)mr.size, mt);
    if (mt < 0) return 1;
    VkImportMemoryFdInfoKHR ii = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, 0, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, dup(fd) };
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ii, mr.size, mt };
    VkDeviceMemory mem; r = vkAllocateMemory(dev, &ai, 0, &mem);
    printf("import the buffer from Android: %s (%d)\n", r == VK_SUCCESS ? "ok" : "FAIL", r);
    if (r) return 1;
    CK(vkBindImageMemory(dev, img, mem, 0));

    VkQueue q; vkGetDeviceQueue(dev, 0, 0, &q);
    VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, 0, 0, 0 }; VkCommandPool pool; CK(vkCreateCommandPool(dev, &pci, 0, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 }; VkCommandBuffer cb; CK(vkAllocateCommandBuffers(dev, &cai, &cb));
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, 0, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT }; CK(vkBeginCommandBuffer(cb, &bi));
    VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageMemoryBarrier b1 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, rng };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, &b1);
    VkClearColorValue red = { .float32 = { 1, 0, 0, 1 } };
    vkCmdClearColorImage(cb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &red, 1, &rng);
    CK(vkEndCommandBuffer(cb));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; VkFence fence; CK(vkCreateFence(dev, &fci, 0, &fence));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, 0, 0, 0, 0, 1, &cb };
    CK(vkQueueSubmit(q, 1, &si, fence)); CK(vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull));
    printf("drew a red fill into the buffer with the GPU\n");
    char k = 'k'; write(s, &k, 1);
    return 0;
}

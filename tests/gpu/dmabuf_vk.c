/* Can Turnip export a Vulkan image as a dma-buf, and import one back? Prints what it finds. */
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <stdlib.h>

#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { printf("FAIL %s = %d\n", #x, r_); return 1; } } while (0)

static int memtype(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return -1;
}

int main(void) {
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    VkInstance inst; CK(vkCreateInstance(&ici, 0, &inst));
    uint32_t n = 1; VkPhysicalDevice pd; vkEnumeratePhysicalDevices(inst, &n, &pd);
    if (!n) { printf("no device\n"); return 1; }
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pd, &pp); printf("device: %s\n", pp.deviceName);

    const char *ext[] = { "VK_KHR_external_memory", "VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf" };
    float prio = 1; VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, 0, 0, 1, &qi, 0, 0, 3, ext };
    VkDevice dev; CK(vkCreateDevice(pd, &dci, 0, &dev));
    PFN_vkGetMemoryFdKHR getfd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(dev, "vkGetMemoryFdKHR");
    PFN_vkGetMemoryFdPropertiesKHR fdprops = (PFN_vkGetMemoryFdPropertiesKHR)vkGetDeviceProcAddr(dev, "vkGetMemoryFdPropertiesKHR");

    /* A linear colour image like a window buffer would be. */
    VkExternalMemoryImageCreateInfo ex = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, 0, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    VkImageCreateInfo ic = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ex, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM,
        { 1024, 768, 1 }, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_LINEAR,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE };
    VkImage img; VkResult r = vkCreateImage(dev, &ic, 0, &img);
    printf("linear external image: %s\n", r == VK_SUCCESS ? "ok" : "FAIL");
    if (r != VK_SUCCESS) { printf("  (code %d)\n", r); return 1; }
    VkImageSubresource sub = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 }; VkSubresourceLayout lay; vkGetImageSubresourceLayout(dev, img, &sub, &lay);
    printf("  row pitch %llu, size %llu\n", (unsigned long long)lay.rowPitch, (unsigned long long)lay.size);
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, img, &mr);
    VkExportMemoryAllocateInfo ea = { VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, 0, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    int mt = memtype(pd, mr.memoryTypeBits, 0);
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ea, mr.size, mt };
    VkDeviceMemory mem; r = vkAllocateMemory(dev, &ai, 0, &mem);
    printf("exportable allocation (%llu bytes, type %d): %s\n", (unsigned long long)mr.size, mt, r == VK_SUCCESS ? "ok" : "FAIL");
    if (r != VK_SUCCESS) { printf("  (code %d)\n", r); return 1; }
    CK(vkBindImageMemory(dev, img, mem, 0));
    VkMemoryGetFdInfoKHR gi = { VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, 0, mem, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    int fd = -1; r = getfd(dev, &gi, &fd);
    printf("export dma-buf fd: %s (fd %d)\n", r == VK_SUCCESS ? "ok" : "FAIL", fd);
    if (r != VK_SUCCESS) { printf("  (code %d)\n", r); return 1; }
    void *m = mmap(0, mr.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    printf("mmap of the fd: %s\n", m == MAP_FAILED ? "FAIL" : "ok");
    if (m != MAP_FAILED) munmap(m, mr.size);

    /* Import it again into a second allocation: what a compositor-side view of the buffer would need. */
    VkMemoryFdPropertiesKHR fp = { VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR };
    r = fdprops(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &fp);
    printf("memory fd properties: %s (types 0x%x)\n", r == VK_SUCCESS ? "ok" : "FAIL", fp.memoryTypeBits);
    int fd2 = dup(fd);
    VkImportMemoryFdInfoKHR ii = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, 0, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd2 };
    VkMemoryAllocateInfo ai2 = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ii, mr.size, mt };
    VkDeviceMemory mem2; r = vkAllocateMemory(dev, &ai2, 0, &mem2);
    printf("import dma-buf: %s\n", r == VK_SUCCESS ? "ok" : "FAIL");
    if (r != VK_SUCCESS) printf("  (code %d)\n", r);

    /* And a buffer from the system heap, the way another process would hand one over. */
    printf("done\n");
    return 0;
}

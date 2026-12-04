/* Runs natively on Android (bionic, the phone's own Vulkan driver): which buffer-sharing extensions does it have? */
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

int main(void) {
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    VkInstance inst;
    VkResult r = vkCreateInstance(&ici, 0, &inst);
    if (r != VK_SUCCESS) { printf("vkCreateInstance failed: %d\n", r); return 1; }
    uint32_t n = 0; vkEnumeratePhysicalDevices(inst, &n, 0);
    VkPhysicalDevice pds[8]; if (n > 8) n = 8; vkEnumeratePhysicalDevices(inst, &n, pds);
    for (uint32_t d = 0; d < n; d++) {
        VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(pds[d], &p);
        printf("device %u: %s, Vulkan %u.%u.%u, driver 0x%x\n", d, p.deviceName, VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion), p.driverVersion);
        uint32_t ne = 0; vkEnumerateDeviceExtensionProperties(pds[d], 0, &ne, 0);
        VkExtensionProperties *e = malloc(ne * sizeof *e); vkEnumerateDeviceExtensionProperties(pds[d], 0, &ne, e);
        const char *want[] = { "VK_EXT_external_memory_dma_buf", "VK_ANDROID_external_memory_android_hardware_buffer", "VK_EXT_image_drm_format_modifier",
            "VK_KHR_external_memory_fd", "VK_EXT_queue_family_foreign", "VK_KHR_external_semaphore_fd", "VK_KHR_sampler_ycbcr_conversion", 0 };
        for (int i = 0; want[i]; i++) {
            int has = 0; for (uint32_t k = 0; k < ne; k++) if (!strcmp(e[k].extensionName, want[i])) has = 1;
            printf("  %s %s\n", has ? "yes" : "NO ", want[i]);
        }
        printf("  (%u extensions in all)\n", ne);
        free(e);
    }
    return 0;
}

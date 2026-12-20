/* VK_LAYER_BOX_drm: gives the GPU its DRM identity.
 *
 * Turnip on KGSL has no DRM device, so it reports no VK_EXT_physical_device_drm numbers; Zink, ANGLE and KWin pick the Vulkan device by comparing
 * those numbers with the device number of the render node they were given, and with none to compare they refuse ("ZINK: failed to choose pdev").
 * boxld gives every program the same stand-in node (renderD128, 226:128). This layer makes Vulkan say the same: the physical device has a render
 * node, 226:128. One identity everywhere replaces the per-program tricks (fake drmGetDevice2 device, 0:0 through the fd, ...).
 *
 * Implicit layer (see box_drm.json, written by the app into /usr/share/vulkan/implicit_layer.d). Off with BOX_NO_VKDRM=1 or BOX_VK_DRM=off;
 * BOX_VK_DRM=<major>:<minor> changes the number (default 226:128). It never overrides a driver that reports a render node of its own. */
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#define EXPORT __attribute__((visibility("default")))

struct inst {
    void *key;                                               /* the loader's dispatch pointer: the same for an instance and its physical devices */
    PFN_vkGetInstanceProcAddr gipa;
    PFN_vkDestroyInstance destroy;
    PFN_vkGetPhysicalDeviceProperties2 props2;
    PFN_vkGetPhysicalDeviceProperties2 props2khr;
    PFN_vkEnumerateDeviceExtensionProperties enumext;
};
static struct inst insts[16];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static PFN_vkGetDeviceProcAddr next_gdpa;

static int drm_major = 226, drm_minor = 128, drm_off;

static void config(void) {
    static int done;
    if (done) return;
    done = 1;
    const char *v = getenv("BOX_VK_DRM");
    if (getenv("BOX_NO_VKDRM") || (v && !strcmp(v, "off"))) { drm_off = 1; return; }
    if (v && *v) { char *e; long a = strtol(v, &e, 10); if (*e == ':') { drm_major = (int)a; drm_minor = (int)strtol(e + 1, 0, 10); } }
}
static void *key_of(void *dispatchable) { return dispatchable ? *(void **)dispatchable : 0; }
static struct inst *find(void *dispatchable) {
    void *k = key_of(dispatchable);
    struct inst *r = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < 16; i++) if (insts[i].key == k && k) { r = &insts[i]; break; }
    pthread_mutex_unlock(&lock);
    return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL box_CreateInstance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a, VkInstance *out) {
    VkLayerInstanceCreateInfo *chain = (VkLayerInstanceCreateInfo *)ci->pNext;
    while (chain && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && chain->function == VK_LAYER_LINK_INFO)) chain = (VkLayerInstanceCreateInfo *)chain->pNext;
    if (!chain) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    if (!create) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult r = create(ci, a, out);
    if (r != VK_SUCCESS) return r;
    struct inst n = { .key = key_of(*out), .gipa = gipa };
    n.destroy = (PFN_vkDestroyInstance)gipa(*out, "vkDestroyInstance");
    n.props2 = (PFN_vkGetPhysicalDeviceProperties2)gipa(*out, "vkGetPhysicalDeviceProperties2");
    n.props2khr = (PFN_vkGetPhysicalDeviceProperties2)gipa(*out, "vkGetPhysicalDeviceProperties2KHR");
    n.enumext = (PFN_vkEnumerateDeviceExtensionProperties)gipa(*out, "vkEnumerateDeviceExtensionProperties");
    pthread_mutex_lock(&lock);
    for (int i = 0; i < 16; i++) if (!insts[i].key) { insts[i] = n; break; }
    pthread_mutex_unlock(&lock);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL box_DestroyInstance(VkInstance instance, const VkAllocationCallbacks *a) {
    struct inst *i = find(instance);
    if (!i) return;
    PFN_vkDestroyInstance d = i->destroy;
    pthread_mutex_lock(&lock); memset(i, 0, sizeof *i); pthread_mutex_unlock(&lock);
    if (d) d(instance, a);
}

static VKAPI_ATTR VkResult VKAPI_CALL box_CreateDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo *ci, const VkAllocationCallbacks *a, VkDevice *out) {
    VkLayerDeviceCreateInfo *chain = (VkLayerDeviceCreateInfo *)ci->pNext;
    while (chain && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && chain->function == VK_LAYER_LINK_INFO)) chain = (VkLayerDeviceCreateInfo *)chain->pNext;
    struct inst *i = find(phys);
    if (!chain || !i) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    next_gdpa = chain->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
    PFN_vkCreateDevice create = (PFN_vkCreateDevice)gipa(VK_NULL_HANDLE, "vkCreateDevice");
    if (!create) create = (PFN_vkCreateDevice)i->gipa(VK_NULL_HANDLE, "vkCreateDevice");
    return create ? create(phys, ci, a, out) : VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL box_GetDeviceProcAddr(VkDevice dev, const char *name);

/* The device now has VK_EXT_physical_device_drm (so Zink asks for the numbers). */
static VKAPI_ATTR VkResult VKAPI_CALL box_EnumerateDeviceExtensionProperties(VkPhysicalDevice phys, const char *layer, uint32_t *count, VkExtensionProperties *props) {
    struct inst *i = find(phys);
    if (!i || !i->enumext) return VK_ERROR_INITIALIZATION_FAILED;
    config();
    if (drm_off || layer) return i->enumext(phys, layer, count, props);
    uint32_t n = 0;
    VkResult r = i->enumext(phys, 0, &n, 0);
    if (r != VK_SUCCESS) return r;
    VkExtensionProperties *all = calloc(n + 1, sizeof *all);
    if (!all) return VK_ERROR_OUT_OF_HOST_MEMORY;
    r = i->enumext(phys, 0, &n, all);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) { free(all); return r; }
    uint32_t total = n;
    int has = 0;
    for (uint32_t k = 0; k < n; k++) if (!strcmp(all[k].extensionName, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME)) has = 1;
    if (!has) { strcpy(all[n].extensionName, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME); all[n].specVersion = VK_EXT_PHYSICAL_DEVICE_DRM_SPEC_VERSION; total = n + 1; }
    if (!props) { *count = total; free(all); return VK_SUCCESS; }
    uint32_t m = *count < total ? *count : total;
    memcpy(props, all, m * sizeof *props);
    *count = m;
    free(all);
    return m < total ? VK_INCOMPLETE : VK_SUCCESS;
}

static void fill(VkPhysicalDeviceProperties2 *p) {
    config();
    if (drm_off) return;
    for (VkBaseOutStructure *s = (VkBaseOutStructure *)p->pNext; s; s = s->pNext) {
        if (s->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT) continue;
        VkPhysicalDeviceDrmPropertiesEXT *d = (VkPhysicalDeviceDrmPropertiesEXT *)s;
        if (d->hasRender || d->hasPrimary) continue;          /* the driver knows its own node: leave it */
        d->hasPrimary = VK_FALSE; d->primaryMajor = 0; d->primaryMinor = 0;
        d->hasRender = VK_TRUE; d->renderMajor = drm_major; d->renderMinor = drm_minor;
    }
}
static VKAPI_ATTR void VKAPI_CALL box_GetPhysicalDeviceProperties2(VkPhysicalDevice phys, VkPhysicalDeviceProperties2 *p) {
    struct inst *i = find(phys);
    if (i && i->props2) i->props2(phys, p);
    fill(p);
}
static VKAPI_ATTR void VKAPI_CALL box_GetPhysicalDeviceProperties2KHR(VkPhysicalDevice phys, VkPhysicalDeviceProperties2 *p) {
    struct inst *i = find(phys);
    PFN_vkGetPhysicalDeviceProperties2 f = i ? (i->props2khr ? i->props2khr : i->props2) : 0;
    if (f) f(phys, p);
    fill(p);
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL box_GetInstanceProcAddr(VkInstance instance, const char *name) {
    if (!strcmp(name, "vkGetInstanceProcAddr")) return (PFN_vkVoidFunction)box_GetInstanceProcAddr;
    if (!strcmp(name, "vkCreateInstance")) return (PFN_vkVoidFunction)box_CreateInstance;
    if (!strcmp(name, "vkDestroyInstance")) return (PFN_vkVoidFunction)box_DestroyInstance;
    if (!strcmp(name, "vkCreateDevice")) return (PFN_vkVoidFunction)box_CreateDevice;
    if (!strcmp(name, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)box_GetDeviceProcAddr;
    if (!strcmp(name, "vkEnumerateDeviceExtensionProperties")) return (PFN_vkVoidFunction)box_EnumerateDeviceExtensionProperties;
    if (!strcmp(name, "vkGetPhysicalDeviceProperties2")) return (PFN_vkVoidFunction)box_GetPhysicalDeviceProperties2;
    if (!strcmp(name, "vkGetPhysicalDeviceProperties2KHR")) return (PFN_vkVoidFunction)box_GetPhysicalDeviceProperties2KHR;
    struct inst *i = find(instance);
    return i ? i->gipa(instance, name) : 0;
}
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL box_GetDeviceProcAddr(VkDevice dev, const char *name) {
    if (!strcmp(name, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)box_GetDeviceProcAddr;
    return next_gdpa ? next_gdpa(dev, name) : 0;
}

EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *s) {
    if (!s || s->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) return VK_ERROR_INITIALIZATION_FAILED;
    if (s->loaderLayerInterfaceVersion > 2) s->loaderLayerInterfaceVersion = 2;
    s->pfnGetInstanceProcAddr = box_GetInstanceProcAddr;
    s->pfnGetDeviceProcAddr = box_GetDeviceProcAddr;
    s->pfnGetPhysicalDeviceProcAddr = 0;
    return VK_SUCCESS;
}

/*
 * Standalone VA-API tunnel probe.
 *
 * Runs inside the guest under boxld, drives the real libva.so in /nb against
 * libbox_drv_video.so, pushes one H.264 picture through the AF_UNIX tunnel to
 * the app's MediaCodec bridge, and reports every step.  This is what Firefox
 * does, minus the browser, so it isolates driver/libva/tunnel/MediaCodec.
 *
 * Build (Alpine via boxld):  gcc -O2 -Wall -o /tmp/boxprobe boxprobe.c -L/nb -lva -lva-drm
 * Run (as dev.box):          BOX_ROOT=... BOX_LD=... BOX_BINDS=/nb=...:... boxld /tmp/boxprobe
 */
#include <va/va.h>
#include <va/va_drmcommon.h>

/* va_drm.h is not shipped with the driver headers; vaapitest declares it too. */
extern VADisplay vaGetDisplayDRM(int fd);

#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <ucontext.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <xf86drm.h>

extern int drmGetNodeTypeFromFd(int fd);

/* ---- Vulkan enumeration (dlopen the guest loader; no headers in the guest) ----
 * Layouts per vulkan_core.h: VkPhysicalDeviceProperties { apiVersion, driverVersion,
 * vendorID, deviceID (u32), deviceType (i32), deviceName[256] }.  Properties2 chains
 * the EXT drm properties: { sType, pNext, hasPrimary, hasRender (u32), primaryMajor,
 * primaryMinor, renderMajor, renderMinor (i64) }. */
#define VK_APP_INFO            1
#define VK_INST_CREATE_INFO    2
#define VK_PDEV_PROPS2         4
#define VK_DRM_PROPS_EXT       1000353000

/* Raw VkPhysicalDeviceProperties buffer. The real layout (vulkan_core.h) is
 * sType@0, pNext@8, apiVersion@16, driverVersion@20, vendorID@24, deviceID@28,
 * deviceType@32, deviceName@36[256], pipelineCacheUUID@292, limits@308... —
 * the loader writes ~800 bytes, so use a generous raw buffer, not a struct. */
typedef struct {
    uint32_t sType, hasPrimary, hasRender;
    int64_t primaryMajor, primaryMinor, renderMajor, renderMinor;
} vk_drm_props;

static void dump_vulkan(void)
{
    fprintf(stderr, "[vk] dlopen libvulkan.so.1\n");
    void *h = dlopen("libvulkan.so.1", RTLD_NOW);
    if (!h) { printf("vulkan: dlopen failed: %s\n", dlerror()); return; }
    void (*create)(void *, void *, void *) = dlsym(h, "vkCreateInstance");
    void (*enum_dev)(void *, uint32_t *, void *) = dlsym(h, "vkEnumeratePhysicalDevices");
    void (*props)(void *, void *) = dlsym(h, "vkGetPhysicalDeviceProperties");
    void (*props2)(void *, void *) = dlsym(h, "vkGetPhysicalDeviceProperties2");
    if (!create || !enum_dev || !props || !props2) { printf("vulkan: dlsym failed\n"); return; }

    /* Layout per the project's vulkan_core.h (1.4.371), which turnip here was
     * built against: VkApplicationInfo { sType@0, pNext@8, pApplicationName@16,
     * applicationVersion@24, pEngineName@32, engineVersion@40, apiVersion@48 }
     * — note the 1.4 field reorder vs the old 1.3 layout. */
    struct { uint32_t sType; void *pNext; const char *name; uint32_t appVersion;
             const char *engine; uint32_t engineVersion; uint32_t apiVersion; } ai = {
        VK_APP_INFO, 0, "boxprobe", 0x00010000, "boxprobe", 0, 0x00401000 };
    struct { uint32_t sType; void *pNext; uint32_t flags; void *ai;
             uint32_t lcount; const char **llayers; uint32_t ecount; const char **lexts; } ci = {
        VK_INST_CREATE_INFO, 0, 0, &ai, 0, 0, 0, 0 };
    void *inst = 0;
    /* vkCreateInstance(const VkInstanceCreateInfo*, const VkAllocationCallbacks*, VkInstance*) */
    fprintf(stderr, "[vk] creating instance\n");
    create(&ci, 0, &inst);
    fprintf(stderr, "[vk] instance %p\n", inst);
    if (!inst) { printf("vulkan: vkCreateInstance failed (no ICD found?)\n"); return; }

    uint32_t count = 0;
    fprintf(stderr, "[vk] enumerating\n");
    enum_dev(inst, &count, 0);
    printf("vulkan: pdev_count %u\n", count);
    fflush(stdout);
    if (!count) return;
    void **pdevs = calloc(count, sizeof(void *));
    enum_dev(inst, &count, pdevs);
    for (uint32_t i = 0; i < count; i++) {
        uint8_t pbuf[1024];
        memset(pbuf, 0, sizeof pbuf);
        props(pdevs[i], pbuf);
        /* Project header layout (no sType/pNext): apiVersion@0, driverVersion@4,
         * vendorID@8, deviceID@12, deviceType@16, deviceName@20[256]. */
        uint32_t api = *(const uint32_t *)(pbuf + 0);
        int32_t dtype = *(const int32_t *)(pbuf + 16);
        char *name = (char *)(pbuf + 20);
        /* VkPhysicalDeviceProperties2 { sType@0, pNext@8, props@16 }; chain the
         * DRM ext { sType, pNext, hasPrimary, hasRender (u32), primaryMajor,
         * primaryMinor (i64), renderMajor, renderMinor (i32) }. */
        struct { uint32_t sType; void *pNext; uint32_t hasPrimary, hasRender;
                 int64_t primaryMajor, primaryMinor; int32_t renderMajor, renderMinor; } dp = {
            VK_DRM_PROPS_EXT, 0, 0, 0, 0, 0, 0, 0, 0 };
        struct { uint32_t sType; void *pNext; uint8_t props[1024]; } p2 = { 3, &dp, {0} };
        memset(p2.props, 0, sizeof p2.props);
        props2(pdevs[i], &p2);
        printf("  pdev %u: %s type %d api %u.%u.%u | drm: hasRender %u render %d:%d primary %lld:%lld\n",
               i, name, dtype,
               api >> 22, (api >> 12) & 0x3ff, api & 0xfff,
               dp.hasRender, dp.renderMajor, dp.renderMinor,
               (long long)dp.primaryMajor, (long long)dp.primaryMinor);
        fflush(stdout);
    }
    free(pdevs);
}

static void dump_drm(int fd)
{
    drmDevicePtr dev = 0;
    int rc = drmGetDevice2(fd, 0, &dev);
    printf("drmGetDevice2(fd): rc %d\n", rc);
    if (rc == 0 && dev) {
        printf("  available_nodes %#x (RENDER=%d) bustype %d\n",
               dev->available_nodes, !!(dev->available_nodes & (1 << DRM_NODE_RENDER)), dev->bustype);
        for (int i = 0; i < DRM_NODE_MAX; i++)
            if (dev->nodes[i]) printf("  nodes[%d]: %s\n", i, dev->nodes[i]);
        drmFreeDevice(&dev);
    }

    drmDevicePtr list[8];
    memset(list, 0, sizeof list);
    int n = drmGetDevices2(0, list, 8);
    printf("drmGetDevices2: %d devices\n", n);
    for (int i = 0; i < n; i++) {
        printf("  dev %d: nodes[%d]=%s available %#x\n", i, DRM_NODE_RENDER,
               list[i]->nodes[DRM_NODE_RENDER] ? list[i]->nodes[DRM_NODE_RENDER] : "(null)",
               list[i]->available_nodes);
        drmFreeDevice(list + i);
    }
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static void segv_handler(int sig, siginfo_t *si, void *uc)
{
    ucontext_t *u = uc;
    unsigned long pc = u->uc_mcontext.pc;
    fprintf(stderr, "[segv] pc %p addr %p\n", (void *)pc, si->si_addr);
    Dl_info di;
    if (dladdr((void *)pc, &di))
        fprintf(stderr, "[segv] module %s sym %s off %ld\n",
                di.dli_fname ? di.dli_fname : "?",
                di.dli_sname ? di.dli_sname : "?",
                di.dli_saddr ? (long)((char *)pc - (char *)di.dli_saddr) : 0);
    else
        fprintf(stderr, "[segv] dladdr failed (pc outside any module?)\n");
    /* Scan the stack for plausible return addresses and name their modules. */
    unsigned long sp = u->uc_mcontext.sp;
    unsigned long *stk = (unsigned long *)(sp & ~15UL);
    for (int i = 0; i < 64; i++) {
        unsigned long w = stk[i];
        if (w < 0x1000 || w > 0x7ffffffff000UL) continue;
        Dl_info d2;
        if (dladdr((void *)w, &d2) && d2.dli_fname)
            fprintf(stderr, "[segv] stack[%d] %lx -> %s+%ld\n", i, w,
                    d2.dli_fname, d2.dli_saddr ? (long)(w - (unsigned long)d2.dli_saddr) : 0);
    }
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) { _exit(139); }
    if (fd >= 0) {
        static char maps[65536];
        int n = read(fd, maps, sizeof maps - 1);
        if (n > 0) {
            maps[n] = 0;
            char *p = maps, *nl;
            while ((nl = strchr(p, '\n'))) {
                *nl = 0;
                unsigned long lo, hi;
                if (sscanf(p, "%lx-%lx ", &lo, &hi) == 2 && lo <= pc && pc < hi)
                    fprintf(stderr, "[segv] mapping: %s\n", p);
                p = nl + 1;
            }
        }
    }
    close(fd);
    _exit(139);
}

int main(void)
{
    int fd, maj = 0, min = 0;
    setbuf(stdout, 0); /* unbuffered: a segv must not swallow the trace */
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = segv_handler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, 0);
    sigaction(SIGBUS, &sa, 0);
    VADisplay dpy;
    VAStatus st;
    VAConfigID cfg;
    VASurfaceID surf;
    VAContextID vctx;
    VABufferID picbuf, slbuf, bufs[2];
    VAPictureParameterBufferH264 pic;
    /* A real IDR slice header for a 320x240 baseline frame; the macroblock
     * data after it is junk, which is fine: the bridge answers every picture,
     * failed ones with fd -1. */
    uint8_t slice[] = {
        0x65, 0x88, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x01, 0xa5, 0x2f, 0xd8, 0x21, 0xff, 0xfe, 0x0f,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
    };
    const int w = 320, h = 240;
    double t0, t1;

    fd = open("/dev/dri/renderD128", O_RDWR);
    printf("renderD128: fd %d\n", fd);
    if (fd < 0) { printf("cannot open render node\n"); return 1; }

    {
        struct stat st;
        if (fstat(fd, &st) == 0)
            printf("fstat: mode %o rdev %u:%u size %lld\n", st.st_mode & 0170000,
                   (unsigned)(st.st_rdev >> 8) & 0xff, (unsigned)st.st_rdev & 0xff,
                   (long long)st.st_size);
        printf("drmGetNodeTypeFromFd: %d (0=primary 1=control 2=render)\n",
               drmGetNodeTypeFromFd(fd));
        /* raw statx, what Mesa prefers; offsets per arm64 struct statx */
        struct { unsigned mask, blksize; unsigned long attr; unsigned nlink, uid, gid;
                 unsigned short mode, spare; unsigned long ino, size, blocks, amask;
                 char pad[64]; unsigned devmaj, devmin; } sx;
        memset(&sx, 0, sizeof(sx));
        long r = syscall(291, fd, "", 0x1000, 0xfff, &sx);
        printf("statx(fd): r=%ld mode=%o dev %u:%u size=%lu\n",
               r, sx.mode & 0170000, sx.devmaj, sx.devmin, sx.size);
    }

    dump_drm(fd);
    dump_vulkan();

    dpy = vaGetDisplayDRM(fd);
    printf("display: %s\n", dpy ? "ok" : "NULL");
    if (!dpy) return 1;

    t0 = now_ms();
    st = vaInitialize(dpy, &maj, &min);
    printf("vaInitialize: %d (libva %d.%d) in %.1f ms\n", st, maj, min, now_ms() - t0);
    if (st != VA_STATUS_SUCCESS) return 1;

    st = vaCreateConfig(dpy, VAProfileH264High, VAEntrypointVLD, NULL, 0, &cfg);
    printf("vaCreateConfig(H264High/VLD): %d (cfg %u)\n", st, cfg);
    if (st != VA_STATUS_SUCCESS) return 1;

    st = vaCreateSurfaces(dpy, VA_RT_FORMAT_YUV420, w, h, &surf, 1, NULL, 0);
    printf("vaCreateSurfaces(%dx%d): %d (surf %u)\n", w, h, st, surf);
    if (st != VA_STATUS_SUCCESS) return 1;

    st = vaCreateContext(dpy, cfg, w, h, 0, &surf, 1, &vctx);
    printf("vaCreateContext: %d (ctx %u)\n", st, vctx);
    if (st != VA_STATUS_SUCCESS) return 1;

    memset(&pic, 0, sizeof(pic));
    pic.picture_width_in_mbs_minus1 = 19;    /* 320 */
    pic.picture_height_in_mbs_minus1 = 14;   /* 240 */
    pic.num_ref_frames = 2;
    pic.seq_fields.bits.chroma_format_idc = 1;
    pic.seq_fields.bits.frame_mbs_only_flag = 1;
    pic.seq_fields.bits.direct_8x8_inference_flag = 1;
    pic.seq_fields.bits.log2_max_frame_num_minus4 = 0;
    pic.seq_fields.bits.pic_order_cnt_type = 0;
    pic.seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4 = 2;
    pic.pic_fields.bits.entropy_coding_mode_flag = 1;
    pic.pic_fields.bits.weighted_bipred_idc = 1;
    pic.pic_fields.bits.deblocking_filter_control_present_flag = 1;
    pic.pic_fields.bits.reference_pic_flag = 1;

    st = vaCreateBuffer(dpy, vctx, VAPictureParameterBufferType, sizeof(pic), 1, &pic, &picbuf);
    printf("vaCreateBuffer(pic): %d\n", st);
    st = vaCreateBuffer(dpy, vctx, VASliceDataBufferType, sizeof(slice), 1, slice, &slbuf);
    printf("vaCreateBuffer(slice): %d\n", st);
    if (st != VA_STATUS_SUCCESS) return 1;
    bufs[0] = picbuf; bufs[1] = slbuf;

    st = vaBeginPicture(dpy, vctx, surf);
    printf("vaBeginPicture: %d\n", st);
    st = vaRenderPicture(dpy, vctx, bufs, 2);
    printf("vaRenderPicture: %d\n", st);

    t0 = now_ms();
    st = vaEndPicture(dpy, vctx);
    printf("vaEndPicture: %d in %.1f ms\n", st, now_ms() - t0);

    t0 = now_ms();
    st = vaSyncSurface(dpy, surf);
    printf("vaSyncSurface: %d in %.1f ms\n", st, now_ms() - t0);
    if (st != VA_STATUS_SUCCESS) return 1;

    {
        VADRMPRIMESurfaceDescriptor desc;
        int i, j;
        memset(&desc, 0, sizeof(desc));
        st = vaExportSurfaceHandle(dpy, surf, VA_SURFACE_ATTRIB_MEM_TYPE_KERNEL_DRM, 0, &desc);
        printf("vaExportSurfaceHandle: %d\n", st);
        if (st == VA_STATUS_SUCCESS) {
            printf("surface %ux%u fourcc %s, objects %u, layers %u\n", desc.width, desc.height,
                   (const char *)&desc.fourcc, desc.num_objects, desc.num_layers);
            for (i = 0; i < (int)desc.num_objects; i++)
                printf("  obj %d: fd %d size %u modifier %llu\n", i, desc.objects[i].fd,
                       desc.objects[i].size, (unsigned long long)desc.objects[i].drm_format_modifier);
            for (j = 0; j < (int)desc.num_layers; j++) {
                printf("  layer %d: drm_format %s planes %u", j,
                       (const char *)&desc.layers[j].drm_format, desc.layers[j].num_planes);
                for (i = 0; i < (int)desc.layers[j].num_planes; i++)
                    printf(" [obj %u off %u pitch %u]", desc.layers[j].object_index[i],
                           desc.layers[j].offset[i], desc.layers[j].pitch[i]);
                printf("\n");
            }
        }
    }

    t1 = now_ms();
    printf("total: %.1f ms\n", t1 - t0);
    vaTerminate(dpy);
    close(fd);
    return 0;
}
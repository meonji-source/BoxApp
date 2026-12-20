/* Box's stand-in for the GPU a desktop compositor expects, loaded with LD_PRELOAD into KWin (or Mutter, ...).
 *
 * Android's EGL and Vulkan cannot import a dma-buf that the Linux GPU driver allocated, so frames must live in buffers
 * Box allocated (hardware buffers shared as dma-bufs, box_buffers_v1). A desktop allocates its frames with
 * gbm_bo_create*(); this library answers those calls by asking Box for a buffer and importing the dma-buf it gets
 * into Mesa's GBM (gbm_bo_import), so everything else about the buffer is Mesa's own: EGL can render into it,
 * Zink on the Adreno draws into the very same memory Box then shows. gbm_bo_get_fd() hands back the descriptor Box
 * gave out, so Box recognises the buffer when the desktop submits it through linux-dmabuf.
 *
 * It also gives libdrm a device to find: the compositor learns the render node number from Box (226:128) and looks it up
 * with drmGetDeviceFromDevId(); this answers with /dev/null (Mesa GBM refuses a regular file but accepts a character device). */
#define _GNU_SOURCE
#include "../hal/box_hal.h"
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <unwind.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <wayland-client.h>
#include "box-buffers-v1-client-protocol.h"

struct gbm_device; struct gbm_bo;
struct gbm_import_fd_data { int fd; uint32_t width, height, stride, format; };
#define GBM_BO_IMPORT_FD 0x5503
#define GBM_BO_USE_RENDERING (1u << 2)

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct wl_display *display;
static struct box_buffers_v1 *boxbuf;
static struct { int fd, stride, size; int got; } last;

static void on_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
    (void)ver;
    (void)d;
    if (!strcmp(iface, "box_buffers_v1")) boxbuf = wl_registry_bind(r, name, &box_buffers_v1_interface, 1);
}
static void on_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener reg_l = { on_global, on_remove };
static void on_stride(void *d, struct box_buffers_v1 *b, int32_t w, int32_t h, int32_t bytes) { (void)d; (void)b; (void)w; (void)h; (void)bytes; }
static void on_fd(void *d, struct box_buffers_v1 *b, struct wl_buffer *buf, int32_t fd, int32_t stride, int32_t size) {
    (void)d; (void)b; (void)buf;
    last.fd = fd; last.stride = stride; last.size = size; last.got = 1;
}
static const struct box_buffers_v1_listener bb_l = { on_stride, on_fd };

/* Where Box's buffers come from. A program under KWin talks to KWin, which does not offer box_buffers_v1: only Box does. Without this the
 * program fell back to the driver's own allocation ("it will not be shown") the moment it believed it had a GPU, which is what a window that
 * never appears, or a stale one, looks like. The allocation only needs a connection to Box, not to the compositor the program draws on:
 * the dma-buf comes back as a file descriptor either way. */
static int box_offers(struct wl_display *d) {
    struct wl_registry *r = wl_display_get_registry(d);
    wl_registry_add_listener(r, &reg_l, NULL);
    wl_display_roundtrip(d);
    return boxbuf != NULL;
}
static int connect_box(void) {
    if (boxbuf) return 1;
    if (!display) display = wl_display_connect(NULL);   /* WAYLAND_DISPLAY: Box itself when the program runs on Box's socket */
    if (display && !box_offers(display)) {              /* KWin's socket: ask Box directly */
        const char *host = getenv("BOX_HOST_SOCKET");
        wl_display_disconnect(display);
        display = wl_display_connect(host && *host ? host : "/tmp/box-wayland/wayland-0");
        if (display) box_offers(display);
    }
    if (!boxbuf) { fprintf(stderr, "boxgbm: no box_buffers_v1 from the program's compositor or from Box\n"); return 0; }
    box_buffers_v1_add_listener(boxbuf, &bb_l, NULL);
    return 1;
}

struct entry { struct gbm_bo *bo; int fd; struct wl_buffer *buffer; struct entry *next; };
static struct entry *entries;

static struct gbm_bo *(*real_import)(struct gbm_device *, uint32_t, void *, uint32_t);
static void (*real_destroy)(struct gbm_bo *);
static struct gbm_bo *(*real_create)(struct gbm_device *, uint32_t, uint32_t, uint32_t, uint32_t);
static int (*real_get_fd)(struct gbm_bo *);

static struct gbm_bo *make(struct gbm_device *dev, uint32_t w, uint32_t h, uint32_t format, uint32_t flags) {
    if (!real_import) *(void **)&real_import = dlsym(RTLD_NEXT, "gbm_bo_import");
    if (!real_create) *(void **)&real_create = dlsym(RTLD_NEXT, "gbm_bo_create");
    if (!real_import || !real_create) return NULL;
    pthread_mutex_lock(&lock);
    struct gbm_bo *bo = NULL;
    if (connect_box()) {
        last.got = 0;
        struct wl_buffer *buffer = box_buffers_v1_create_buffer(boxbuf, w, h, 0);
        wl_display_roundtrip(display);
        if (last.got && last.fd >= 0) {
            struct gbm_import_fd_data d = { last.fd, w, h, (uint32_t)last.stride, format };
            bo = real_import(dev, GBM_BO_IMPORT_FD, &d, flags | GBM_BO_USE_RENDERING);
            if (bo) {
                struct entry *e = calloc(1, sizeof *e);
                e->bo = bo; e->fd = last.fd; e->buffer = buffer; e->next = entries; entries = e;
            } else { close(last.fd); wl_buffer_destroy(buffer); }
        } else wl_buffer_destroy(buffer);
    }
    pthread_mutex_unlock(&lock);
    if (!bo) {
        /* Counted, not just said once: a window that never appears or stays stale is this fallback, and the count
         * (also in /tmp/boxgbm-fallbacks, for diag.sh) tells how often it happened. */
        static int n;
        n++;
        fprintf(stderr, "boxgbm: fallback #%d: Box could not provide a buffer; using the driver's own allocation (it will not be shown)\n", n);
        int fd = open("/tmp/boxgbm-fallbacks", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            char count[16];
            int len = snprintf(count, sizeof count, "%d\n", n);
            if (len > 0 && write(fd, count, (size_t)len) < 0) { /* ignore */ }
            close(fd);
        }
        bo = real_create(dev, w, h, format, flags);
    }
    return bo;
}

struct gbm_bo *gbm_bo_create(struct gbm_device *dev, uint32_t w, uint32_t h, uint32_t format, uint32_t flags) { return make(dev, w, h, format, flags); }
struct gbm_bo *gbm_bo_create_with_modifiers(struct gbm_device *dev, uint32_t w, uint32_t h, uint32_t format, const uint64_t *m, unsigned n) { (void)m; (void)n; return make(dev, w, h, format, 0); }
struct gbm_bo *gbm_bo_create_with_modifiers2(struct gbm_device *dev, uint32_t w, uint32_t h, uint32_t format, const uint64_t *m, unsigned n, uint32_t flags) { (void)m; (void)n; return make(dev, w, h, format, flags); }

static struct entry *find(struct gbm_bo *bo) {
    for (struct entry *e = entries; e; e = e->next) if (e->bo == bo) return e;
    return NULL;
}
int gbm_bo_get_fd(struct gbm_bo *bo) {
    pthread_mutex_lock(&lock);
    struct entry *e = find(bo);
    int fd = e ? dup(e->fd) : -1;
    pthread_mutex_unlock(&lock);
    if (e) return fd;
    if (!real_get_fd) *(void **)&real_get_fd = dlsym(RTLD_NEXT, "gbm_bo_get_fd");
    return real_get_fd ? real_get_fd(bo) : -1;
}
int gbm_bo_get_fd_for_plane(struct gbm_bo *bo, int plane) {
    if (plane != 0) return -1;
    return gbm_bo_get_fd(bo);
}
void gbm_bo_destroy(struct gbm_bo *bo) {
    if (!real_destroy) *(void **)&real_destroy = dlsym(RTLD_NEXT, "gbm_bo_destroy");
    pthread_mutex_lock(&lock);
    for (struct entry **p = &entries; *p; p = &(*p)->next)
        if ((*p)->bo == bo) {
            struct entry *e = *p; *p = e->next;
            close(e->fd); wl_buffer_destroy(e->buffer); wl_display_flush(display); free(e);
            break;
        }
    pthread_mutex_unlock(&lock);
    if (real_destroy) real_destroy(bo);
}

/* ---- libdrm: a device to find ---- */
typedef struct { char fullname[512]; } platform_bus;
typedef struct { char **compatible; } platform_dev;
typedef struct _drmDevice {
    char **nodes; int available_nodes; int bustype;
    union { void *pci; void *usb; platform_bus *platform; void *host1x; } businfo;
    union { void *pci; void *usb; platform_dev *platform; void *host1x; } deviceinfo;
} drmDevice, *drmDevicePtr;

struct fake { drmDevice dev; char *nodes[3]; char path[64]; platform_bus bus; platform_dev info; char *compat[2]; struct fake *next; };
static struct fake *fakes;
#define NODE_DEV makedev(226, 128)

static struct fake *new_fake_path(const char *path) {
    struct fake *f = calloc(1, sizeof *f);
    snprintf(f->path, sizeof f->path, "%s", path);
    f->nodes[2] = f->path;
    f->dev.nodes = f->nodes; f->dev.available_nodes = 1 << 2; f->dev.bustype = 2; /* DRM_BUS_PLATFORM */
    snprintf(f->bus.fullname, sizeof f->bus.fullname, "box-gpu");
    f->compat[0] = "box,gpu"; f->info.compatible = f->compat;
    f->dev.businfo.platform = &f->bus; f->dev.deviceinfo.platform = &f->info;
    pthread_mutex_lock(&lock); f->next = fakes; fakes = f; pthread_mutex_unlock(&lock);
    return f;
}
static struct fake *new_fake(void) {
    const char *p = getenv("BOX_RENDER_NODE");
    return new_fake_path(p && *p ? p : "/dev/null");
}
/* KWin asks its EGL device for the DRM node it draws on (EGL_EXT_device_drm_render_node) and tells its clients that device in the dmabuf
 * feedback. Zink on Turnip (KGSL) has no DRM device, so Mesa answers with nothing and KWin advertises no usable GPU ("Failed to open drm
 * node"; Chromium then finds none). With BOX_RENDER_NODE set (boxld's stand-in node), the device lists the extension and an empty answer
 * becomes that node. Both the call by name and the one through eglGetProcAddress are covered. Without BOX_RENDER_NODE nothing changes. */
#define EGL_DRM_DEVICE_FILE_EXT 0x3233
#define EGL_DRM_RENDER_NODE_FILE_EXT 0x3377
#define EGL_EXTENSIONS_ 0x3055
#define NODE_FOR_ZINK "/dev/shm/box-gpu-node"                 /* what drmGetDevice2 (below) names for Zink: not a DRM device, nobody else may be told it */
static int is_kwin;                                          /* set by the constructor below (in_kwin) */
static const char *ask(int q);
static int interposing(void);
const char *eglQueryDeviceStringEXT(void *dev, int name) {
    const char *(*real)(void *, int) = dlsym(RTLD_NEXT, "eglQueryDeviceStringEXT");
    const char *r = real ? real(dev, name) : 0;
    const char *node = getenv("BOX_RENDER_NODE");
    if (!node || !*node || !interposing()) return r;
    if (name == EGL_DRM_RENDER_NODE_FILE_EXT || name == EGL_DRM_DEVICE_FILE_EXT) return r && *r && strcmp(r, NODE_FOR_ZINK) ? r : node;   /* Mesa now answers with the fake path: hand out the real stand-in */
    if (name == EGL_EXTENSIONS_ && hal_streq(ask(HAL_Q_EGL_EXT), "drm")) {
        /* KWin checks the device's extension string before it asks for the node, so the name has to be in it. Only KWin: Chromium (ANGLE) reads
         * the same string, and with the extension listed it takes a DRM/GBM path the stand-in cannot serve and turns GPU compositing off. */
        static char *list;
        if (!list) {
            static const char add[] = " EGL_EXT_device_drm_render_node EGL_EXT_device_drm";
            unsigned long n = (r ? strlen(r) : 0) + sizeof add;
            list = malloc(n);
            if (!list) return r;
            snprintf(list, n, "%s%s", r ? r : "", add);
        }
        return list;
    }
    return r;
}
void (*eglGetProcAddress(const char *name))(void) {
    void (*(*real)(const char *))(void) = dlsym(RTLD_NEXT, "eglGetProcAddress");
    if (name && !strcmp(name, "eglQueryDeviceStringEXT")) return (void (*)(void))eglQueryDeviceStringEXT;
    return real ? real(name) : 0;
}
/* Zink chooses the Vulkan device by the DRM device number it reads from the descriptor: drmGetDevice2(fd), then stat() of
 * the render node that device names. boxld's stand-in node is a memfd whose fstat says 226:128, and Turnip reports no DRM
 * numbers, so no physical device matches and Zink refuses to make a screen ("failed to choose pdev", no OpenGL anywhere).
 * Answering for that descriptor with a device whose node has no device number (0:0) makes Zink take the one GPU there is.
 * The node itself stays 226:128 for everyone else (KWin's dmabuf feedback, libdrm's lookups). */
static int boxld_node(int fd) {
    char link[32], path[256];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, path, sizeof path - 1);
    if (n <= 0) return 0;
    path[n] = 0;
    return !strncmp(path, "/memfd:box-drm", 14);          /* how boxld creates the node (tools/boxroot) */
}
/* The fake device is for Zink (inside libgallium). Mesa's libEGL asks the same question about the same descriptor (ANGLE's EGL in Chromium's GPU
 * process), cannot use the fake node as a DRM device and Chromium drops GPU compositing; for libEGL the answer stays what libdrm gives. */
static int in_chromium(void) {                              /* process name, read once, with no stdio: this runs inside Chromium's own processes */
    static int known = -1;
    if (known < 0) {
        char c[32] = ""; int fd = open("/proc/self/comm", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { ssize_t n = read(fd, c, sizeof c - 1); if (n < 0) n = 0; c[n] = 0; close(fd); }
        known = !strncmp(c, "chrom", 5);
    }
    return known;
}
static int called_from_zink(void *ret) {                    /* Mesa's gallium driver (libgallium-*.so, zink_dri.so): the only one that needs the fake */
    Dl_info i;
    return dladdr(ret, &i) && i.dli_fname && (strstr(i.dli_fname, "gallium") || strstr(i.dli_fname, "zink"));
}
static int consumer(void) { return in_chromium() ? HAL_C_CHROMIUM : is_kwin ? HAL_C_KWIN : HAL_C_DEFAULT; }
/* BOX_HAL from the environment, else the one line in /etc/box-hal (same syntax; see tools/hal/box_hal.h). */
static const char *hal_override(void) {
    static char file[256]; static int read_done;
    const char *e = getenv("BOX_HAL");
    if (e) return e;
    if (!read_done) {
        read_done = 1;
        int fd = open("/etc/box-hal", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { ssize_t n = read(fd, file, sizeof file - 1); close(fd); if (n < 0) n = 0; while (n > 0 && (file[n-1] == '\n' || file[n-1] == ' ')) n--; file[n] = 0; }
    }
    return file[0] ? file : 0;
}
/* The HAL table answer for this process (tools/hal/box_hal.h), logged once. */
/* The GPU has its DRM identity when the Vulkan layer is installed (the "auto" note in box_hal.h). */
static int layer_present(void) {
    static int known = -1;
    if (known < 0) known = !getenv("BOX_NO_VKDRM") && access("/usr/share/vulkan/implicit_layer.d/box_drm.json", R_OK) == 0;
    return known;
}
static const char *ask(int q) {
    static char buf[HAL_NQ][24];
    const char *how, *r = hal_ask(consumer(), q, hal_override(), buf[q], sizeof buf[q], &how);
    { static char pk[HAL_NQ][24]; const char *picked = hal_pick(r, layer_present(), pk[q], sizeof pk[q]); if (picked != r) { r = picked; how = layer_present() ? "table, Vulkan layer present" : "table, no Vulkan layer"; } }
    hal_log(hal_cname[consumer()], hal_qname[q], r, how);
    return r;
}
/* HAL_Q_INTERPOSE: decided once per process; "off" means every replacement below is a plain call to the real function (no logging, no /proc reads). */
static int interposing(void) {
    static int on = -1;
    if (on < 0) { char buf[24]; const char *how; on = !hal_streq(hal_ask(consumer(), HAL_Q_INTERPOSE, hal_override(), buf, sizeof buf, &how), "off"); }
    return on;
}
int drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *device) {
    if (interposing() && device && boxld_node(fd)) {
        const char *who = ask(HAL_Q_FAKE_DEV);                 /* zink: only Mesa's gallium/zink asks get the fake; all: every caller; none: nobody */
        if (hal_streq(who, "all") || (hal_streq(who, "zink") && called_from_zink(__builtin_return_address(0)))) { *device = &new_fake_path(NODE_FOR_ZINK)->dev; return 0; }
    }
    int (*real)(int, uint32_t, drmDevicePtr *) = dlsym(RTLD_NEXT, "drmGetDevice2");
    return real ? real(fd, flags, device) : -ENODEV;
}
int stat(const char *path, struct stat *st) {
    if (interposing() && path && st && !strcmp(path, NODE_FOR_ZINK) && hal_streq(ask(HAL_Q_NODE_STAT), "file")) { memset(st, 0, sizeof *st); st->st_mode = S_IFREG | 0644; return 0; }
    static int (*real)(const char *, struct stat *);
    if (!real) *(void **)&real = dlsym(RTLD_NEXT, "stat");
    return real ? real(path, st) : -1;
}
int drmGetDeviceFromDevId(dev_t rdev, uint32_t flags, drmDevicePtr *device) {
    int r;
    if (rdev == NODE_DEV && device) { *device = &new_fake()->dev; r = 0; }
    else {
        int (*real)(dev_t, uint32_t, drmDevicePtr *) = dlsym(RTLD_NEXT, "drmGetDeviceFromDevId");
        r = real ? real(rdev, flags, device) : -ENOENT;
    }
    if (getenv("BOX_DRM_LOG")) {                                /* who asks for which device number, and what it is told */
        char who[64] = "?"; FILE *f = fopen("/proc/self/comm", "r");
        if (f) { if (fgets(who, sizeof who, f)) who[strcspn(who, "\n")] = 0; fclose(f); }
        fprintf(stderr, "boxgbm: %s: drmGetDeviceFromDevId(%u:%u) = %d\n", who, major(rdev), minor(rdev), r);
    }
    return r;
}
/* A program that lists the GPUs itself (Firefox, to find the render node for its dma-buf frames) gets the same stand-in
 * when the system has none. */
int drmGetDevices2(uint32_t flags, drmDevicePtr devices[], int max) {
    int (*real)(uint32_t, drmDevicePtr[], int) = dlsym(RTLD_NEXT, "drmGetDevices2");
    int n = real ? real(flags, devices, max) : 0;
    if (n > 0) return n;
    if (devices && max > 0) devices[0] = &new_fake()->dev;
    return 1;
}
int drmGetDevices(drmDevicePtr devices[], int max) { return drmGetDevices2(0, devices, max); }
void drmFreeDevice(drmDevicePtr *device) {
    if (device && *device) {
        pthread_mutex_lock(&lock);
        for (struct fake **p = &fakes; *p; p = &(*p)->next)
            if (&(*p)->dev == *device) { struct fake *f = *p; *p = f->next; free(f); *device = NULL; pthread_mutex_unlock(&lock); return; }
        pthread_mutex_unlock(&lock);
    }
    void (*real)(drmDevicePtr *) = dlsym(RTLD_NEXT, "drmFreeDevice");
    if (real) real(device);
}

/* ---- a note on where a crash happened (musl has no backtrace()) ---- */
static int is_kwin;                                          /* set at load; the rescues in this file are for KWin only, other programs behave as usual */
struct bt { int n; };
static _Unwind_Reason_Code bt_frame(struct _Unwind_Context *c, void *arg) {
    struct bt *b = arg; uintptr_t ip = _Unwind_GetIP(c);
    if (!ip || b->n >= 40) return _URC_END_OF_STACK;
    Dl_info i;
    if (dladdr((void *)ip, &i) && i.dli_fname)
        fprintf(stderr, "  #%d %s (%s+0x%lx)\n", b->n, i.dli_fname, i.dli_sname ? i.dli_sname : "?", i.dli_sname ? (unsigned long)(ip - (uintptr_t)i.dli_saddr) : (unsigned long)(ip - (uintptr_t)i.dli_fbase));
    else fprintf(stderr, "  #%d %p\n", b->n, (void *)ip);
    b->n++; return _URC_NO_REASON;
}
static void print_stack(const char *why) {
    fprintf(stderr, "boxgbm: %s, stack:\n", why);
    _Unwind_Reason_Code (*bt)(_Unwind_Trace_Fn, void *) = dlsym(RTLD_DEFAULT, "_Unwind_Backtrace");
    struct bt b = {0}; if (bt) bt(bt_frame, &b);
}
static void sym(const char *tag, uintptr_t ip) {
    Dl_info i;
    if (dladdr((void *)ip, &i) && i.dli_fname)
        fprintf(stderr, "  %s %s (%s+0x%lx)\n", tag, i.dli_fname, i.dli_sname ? i.dli_sname : "?", i.dli_sname ? (unsigned long)(ip - (uintptr_t)i.dli_saddr) : (unsigned long)(ip - (uintptr_t)i.dli_fbase));
}
/* The unwinder cannot cross musl's signal return, so read the interrupted registers directly: where it faulted, who called,
 * and every word on the stack that points into code (a rough but readable call chain). aarch64 ucontext: mcontext at +176. */
static void crashed(int sig, siginfo_t *si, void *uc) {
    uint64_t *m = (uint64_t *)((char *)uc + 176);            /* fault_address, x0..x30, sp, pc */
    uint64_t pc = m[33], sp = m[32], lr = m[31];
    /* KWin uploads a client's shared-memory frame with glTexSubImage2D; when the frame is smaller than the area it was told to
     * copy (a Firefox video frame after a resize), memcpy reads past the mapping and the whole desktop dies. memcpy on aarch64
     * keeps its return address in x30, so skipping the rest of that one copy costs a glitched frame instead of the session. */
    static int skipped;
    if (sig == SIGSEGV && is_kwin) {
        Dl_info di;
        if (dladdr((void *)pc, &di) && di.dli_sname && (!strcmp(di.dli_sname, "memcpy") || !strcmp(di.dli_sname, "memmove")) && skipped < 100000) {
            if (skipped++ < 5) fprintf(stderr, "boxgbm: skipped a copy that ran past its buffer (address %p, length %llx, caller %p)\n", si->si_addr, (unsigned long long)m[3], (void *)lr);
            m[33] = lr;
            return;
        }
    }
    fprintf(stderr, "boxgbm: %s at address %p, pc %p\n", sig == SIGSEGV ? "segmentation fault" : "bus error", si->si_addr, (void *)pc);
    sym("pc", pc); sym("lr", lr);
    fprintf(stderr, "  x0=%llx x1=%llx x2=%llx\n", (unsigned long long)m[1], (unsigned long long)m[2], (unsigned long long)m[3]);
    int shown = 0;
    for (int k = 0; k < 2048 && shown < 30; k++) {
        uintptr_t w = ((uintptr_t *)sp)[k];
        Dl_info i;
        if (w > 0x10000 && dladdr((void *)w, &i) && i.dli_sname && w >= (uintptr_t)i.dli_saddr) { sym("stack", w); shown++; }
    }
    signal(sig, SIG_DFL); raise(sig);
}
/* Qt in the guest is built with assertions on, and one failing inside KWin (Window::transientPlacement) ends the whole
 * desktop. Replacing Qt's assert functions keeps the desktop alive: the condition is logged, and execution goes on. */
static int asserts_seen;
void _Z9qt_assertPKcS0_i(const char *assertion, const char *file, int line) {
    if (asserts_seen++ < 50) fprintf(stderr, "boxgbm: ignored failed assertion %s (%s:%d)\n", assertion, file, line);
}
void _Z11qt_assert_xPKcS0_S0_i(const char *where, const char *what, const char *file, int line) {
    if (asserts_seen++ < 50) fprintf(stderr, "boxgbm: ignored failed assertion %s: %s (%s:%d)\n", where, what, file, line);
}
/* musl's assert(): say which condition failed before the process ends, so the log names it. */
void __assert_fail(const char *expr, const char *file, int line, const char *func) {
    fprintf(stderr, "boxgbm: assert(%s) failed in %s (%s:%d)\n", expr, func ? func : "?", file, line);
    abort();
    for (;;) _exit(134);
}
/* abort() is called from ordinary code, so unlike a signal handler this sees the whole stack that led to it. */
void abort(void) {
    print_stack("abort() called");
    void (*real)(void) = dlsym(RTLD_NEXT, "abort");
    signal(SIGABRT, SIG_DFL);
    if (real) real();
    raise(SIGABRT);
    for (;;) _exit(134);
}
static int exe_has(const char *what) {                        /* the program's name, from its executable or (when started through a wrapper) its comm */
    char b[256]; ssize_t n = readlink("/proc/self/exe", b, sizeof b - 1);
    if (n > 0) { b[n] = 0; if (strstr(b, what)) return 1; }
    FILE *f = fopen("/proc/self/comm", "r");
    if (f) { int k = fgets(b, sizeof b, f) && strstr(b, what); fclose(f); if (k) return 1; }
    return 0;
}
static int in_kwin(void) { return exe_has("kwin"); }         /* the memcpy rescue is for KWin only: elsewhere a crash must stay a crash */
__attribute__((constructor)) static void boxgbm_init(void) {
    is_kwin = in_kwin();
    if (!is_kwin) {
        /* Other programs: only say where a crash happened, for the ones being looked at (ksmserver segfaults at start) or when asked
         * for (BOX_CRASH_TRACE=1). Nothing is rescued, and the signal then ends the program as before. */
        if (getenv("BOX_CRASH_TRACE") || exe_has("ksmserver")) {
            struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = crashed; sa.sa_flags = SA_SIGINFO | SA_NODEFER;
            sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0);
        }
        return;
    }
    /* Say whether the assertion replacements above come first in the symbol lookup. If they do not, a failed Qt assertion in KWin
     * still ends the desktop (this is what the log of a crash loop would show). */
    void *qa = dlsym(RTLD_DEFAULT, "_Z9qt_assertPKcS0_i"), *qx = dlsym(RTLD_DEFAULT, "_Z11qt_assert_xPKcS0_S0_i");
    fprintf(stderr, "boxgbm: assertion replacements %s (qt_assert %p, qt_assert_x %p)\n",
            qa == (void *)_Z9qt_assertPKcS0_i && qx == (void *)_Z11qt_assert_xPKcS0_S0_i ? "first in lookup order" : "NOT first in lookup order",
            qa, qx);
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = crashed; sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0);
}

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
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <ucontext.h>
#include <signal.h>
#include <unwind.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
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

static int connect_box(void) {
    if (boxbuf) return 1;
    if (!display) display = wl_display_connect(NULL);   /* WAYLAND_DISPLAY is the compositor KWin runs in */
    if (!display) return 0;
    struct wl_registry *r = wl_display_get_registry(display);
    wl_registry_add_listener(r, &reg_l, NULL);
    wl_display_roundtrip(display);
    if (!boxbuf) { fprintf(stderr, "boxgbm: the compositor offers no box_buffers_v1\n"); return 0; }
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
        static int said;
        if (!said++) fprintf(stderr, "boxgbm: Box could not provide a buffer; using the driver's own allocation (it will not be shown)\n");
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

int drmGetDeviceFromDevId(dev_t rdev, uint32_t flags, drmDevicePtr *device) {
    if (rdev == NODE_DEV && device) {
        struct fake *f = calloc(1, sizeof *f);
        const char *path = getenv("BOX_RENDER_NODE");
        snprintf(f->path, sizeof f->path, "%s", path ? path : "/dev/null");
        f->nodes[2] = f->path;
        f->dev.nodes = f->nodes; f->dev.available_nodes = 1 << 2; f->dev.bustype = 2; /* DRM_BUS_PLATFORM */
        snprintf(f->bus.fullname, sizeof f->bus.fullname, "box-gpu");
        f->compat[0] = "box,gpu"; f->info.compatible = f->compat;
        f->dev.businfo.platform = &f->bus; f->dev.deviceinfo.platform = &f->info;
        pthread_mutex_lock(&lock); f->next = fakes; fakes = f; pthread_mutex_unlock(&lock);
        *device = &f->dev;
        return 0;
    }
    int (*real)(dev_t, uint32_t, drmDevicePtr *) = dlsym(RTLD_NEXT, "drmGetDeviceFromDevId");
    return real ? real(rdev, flags, device) : -ENOENT;
}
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
/* A leaf function such as memcpy leaves no frame, so the unwinder cannot see past it. The registers saved in the signal
 * context can: pc is where it faulted, lr is the caller's return address, and x0..x2 are memcpy's destination, source
 * and length. The mapping the faulting address falls in tells whether it was unmapped, read-only or a shared buffer. */
static const char *where(uintptr_t ip, char *buf, size_t n) {
    Dl_info i;
    if (dladdr((void *)ip, &i) && i.dli_fname) {
        if (i.dli_sname) snprintf(buf, n, "%s (%s+0x%lx)", i.dli_fname, i.dli_sname, (unsigned long)(ip - (uintptr_t)i.dli_saddr));
        else snprintf(buf, n, "%s (+0x%lx)", i.dli_fname, (unsigned long)(ip - (uintptr_t)i.dli_fbase));
    } else snprintf(buf, n, "%p", (void *)ip);
    return buf;
}
static void crashed(int sig, siginfo_t *si, void *ctx) {
    char b[400];
    fprintf(stderr, "boxgbm: %s at address %p (si_code %d)\n", sig == SIGSEGV ? "segmentation fault" : "bus error", si->si_addr, si->si_code);
#if defined(__aarch64__)
    ucontext_t *uc = ctx;
    fprintf(stderr, "  pc %s\n  lr %s\n  x0 %#lx  x1 %#lx  x2 %#lx  sp %#lx\n",
            where(uc->uc_mcontext.pc, b, sizeof b), where(uc->uc_mcontext.regs[30], b + 200, sizeof b - 200),
            (unsigned long)uc->uc_mcontext.regs[0], (unsigned long)uc->uc_mcontext.regs[1], (unsigned long)uc->uc_mcontext.regs[2],
            (unsigned long)uc->uc_mcontext.sp);
#else
    (void)ctx;
#endif
    FILE *m = fopen("/proc/self/maps", "r");
    if (m) {
        char line[300]; int shown = 0;
        while (fgets(line, sizeof line, m)) {
            unsigned long lo, hi;
            if (sscanf(line, "%lx-%lx", &lo, &hi) == 2 && (uintptr_t)si->si_addr >= lo && (uintptr_t)si->si_addr < hi) { fprintf(stderr, "  maps: %s", line); shown = 1; }
        }
        if (!shown) fprintf(stderr, "  maps: the address is not mapped\n");
        fclose(m);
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
/* abort() is called from ordinary code, so unlike a signal handler this sees the whole stack that led to it. */
void abort(void) {
    print_stack("abort() called");
    void (*real)(void) = dlsym(RTLD_NEXT, "abort");
    signal(SIGABRT, SIG_DFL);
    if (real) real();
    raise(SIGABRT);
    for (;;) _exit(134);
}
__attribute__((constructor)) static void boxgbm_init(void) {
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = crashed; sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
}

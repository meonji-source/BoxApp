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
#include <dlfcn.h>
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
static const char *node_path(void);
static int node_fd(int fd);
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
static struct fake *new_fake(void) { return new_fake_path(node_path()); }
int drmGetDeviceFromDevId(dev_t rdev, uint32_t flags, drmDevicePtr *device) {
    if (rdev == NODE_DEV && device) { *device = &new_fake()->dev; return 0; }
    int (*real)(dev_t, uint32_t, drmDevicePtr *) = dlsym(RTLD_NEXT, "drmGetDeviceFromDevId");
    return real ? real(rdev, flags, device) : -ENOENT;
}
/* Zink asks which device an fd belongs to, then reads that node's device number and picks the Vulkan GPU with the same
 * number. The node here is /dev/null (1:3), no GPU; pointing at a node of our own, with no device number, makes Zink take
 * the one GPU there is. Only the number matters, so "stat" on that path answers as a plain file. */
#define NODE_FOR_ZINK "/dev/shm/box-gpu-node"
int drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *device) {
    if (device && node_fd(fd)) { *device = &new_fake_path(NODE_FOR_ZINK)->dev; return 0; }
    int (*real)(int, uint32_t, drmDevicePtr *) = dlsym(RTLD_NEXT, "drmGetDevice2");
    return real ? real(fd, flags, device) : -ENODEV;
}
int stat(const char *path, struct stat *st) {
    if (path && st && !strcmp(path, NODE_FOR_ZINK)) { memset(st, 0, sizeof *st); st->st_mode = S_IFREG | 0644; return 0; }
    static int (*real)(const char *, struct stat *);
    if (!real) *(void **)&real = dlsym(RTLD_NEXT, "stat");
    return real ? real(path, st) : -1;
}
/* A program that lists the GPUs itself (Firefox, to find the render node for its dma-buf frames; Chromium, when told to
 * use its GBM path) gets the same stand-in: on Android the real nodes belong to the system's driver, which a guest cannot
 * render with. Without BOX_RENDER_NODE the previous answer is kept. */
int drmGetDevices2(uint32_t flags, drmDevicePtr devices[], int max) {
    if (getenv("BOX_RENDER_NODE")) {
        if (devices && max > 0) devices[0] = &new_fake()->dev;
        return 1;
    }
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

/* ---- DRM ioctls on the stand-in render node ---- */
/* libdrm/have a program identify a GPU by opening its render node and asking it who it is (DRM_IOCTL_VERSION, before
 * Mesa GBM will accept the descriptor). The node here is a real character device (/dev/null) so the open succeeds, but
 * the kernel answers the ioctls for /dev/null with an error, which made Chromium decide there is no GPU at all. Answering
 * those questions for the node's descriptor is enough for Mesa, and then everything real is Mesa's own work. */
#include <stdarg.h>
#include <sys/ioctl.h>

#define DRM_IOCTL_VERSION_ 0xc0406400u                 /* _IOWR('d', 0x00, struct drm_version) */
#define DRM_IOCTL_GET_CAP_ 0xc010640cu                 /* _IOWR('d', 0x0c, struct drm_get_cap) */

struct drm_version_s {
    int32_t major, minor, patch;
    uint64_t name_len; char *name;
    uint64_t date_len; char *date;
    uint64_t desc_len; char *desc;
};
struct drm_get_cap_s { uint64_t capability, value; };

static const char *node_path(void) {
    const char *p = getenv("BOX_RENDER_NODE");
    return p && *p ? p : "/dev/null";
}
static int node_fd(int fd) {
    char link[32], path[512];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, path, sizeof path - 1);
    if (n <= 0) return 0;
    path[n] = 0;
    return !strcmp(path, node_path());
}
/* kernel-style: set the length, and copy at most as much as the caller's buffer had room for */
static void drm_str(uint64_t *len, char **p, const char *s) {
    size_t l = strlen(s);
    if (*p && *len) memcpy(*p, s, *len < l ? (size_t)*len : l);
    *len = l;
}
static int (*real_ioctl)(int, int, ...);
int ioctl(int fd, int req, ...) {
    va_list ap; va_start(ap, req); void *arg = va_arg(ap, void *); va_end(ap);
    unsigned long r = (unsigned)req;
    if ((r >> 8 & 0xff) == 'd' && node_fd(fd)) {
        if (r == DRM_IOCTL_VERSION_ && arg) {
            struct drm_version_s *v = arg;
            v->major = 1; v->minor = 0; v->patch = 0;
            drm_str(&v->name_len, &v->name, "box");
            drm_str(&v->date_len, &v->date, "20250101");
            drm_str(&v->desc_len, &v->desc, "Box stand-in GPU");
            return 0;
        }
        if (r == DRM_IOCTL_GET_CAP_ && arg) {
            ((struct drm_get_cap_s *)arg)->value = 0;
            return 0;
        }
        errno = EINVAL;                                /* no modesetting, no dumb buffers: this is a render node stand-in */
        return -1;
    }
    if (!real_ioctl) *(void **)&real_ioctl = dlsym(RTLD_NEXT, "ioctl");
    if (!real_ioctl) { errno = ENOSYS; return -1; }
    return real_ioctl(fd, req, arg);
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

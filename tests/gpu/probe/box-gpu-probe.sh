#!/bin/sh
# BoxApp graphics probe, for Termux (F-Droid / GitHub build of Termux, not the old Play Store one).
#   pkg install -y clang vulkan-headers
#   sh box-gpu-probe.sh
# Builds a small C program from this file and runs it. It only reads GPU/buffer capabilities.
# The full output is also saved to ./box-gpu-probe-report.txt : send that file's contents back.
set -u
cd "$(dirname "$0")" 2>/dev/null || true
command -v clang >/dev/null 2>&1 || { echo "clang is missing: run   pkg install -y clang vulkan-headers"; exit 1; }
W="${TMPDIR:-$HOME}/box-probe-build"; mkdir -p "$W"
sed -n '/^#BOXPROBE_C_BEGIN$/,/^#BOXPROBE_C_END$/p' "$0" | sed '1d;$d' > "$W/box-probe.c"
clang -O1 -o "$W/box-probe" "$W/box-probe.c" -ldl || { echo "build failed"; exit 1; }
{
  echo "date: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  for p in ro.product.model ro.product.device ro.build.version.release ro.build.version.sdk ro.hardware.vulkan ro.hardware.egl ro.board.platform; do
    printf '%s=%s\n' "$p" "$(getprop $p 2>/dev/null)"
  done
  echo "kernel: $(uname -r) $(uname -m)"
  echo "app uid/context: $(id -u) $(cat /proc/self/attr/current 2>/dev/null)"
  grep -E 'MemTotal|MemAvailable' /proc/meminfo
  "$W/box-probe"
} 2>&1 | tee ./box-gpu-probe-report.txt
echo; echo "Saved: $PWD/box-gpu-probe-report.txt"
exit 0
#BOXPROBE_C_BEGIN
/* BoxApp graphics probe: what the Android side of the Adreno really offers.
 *
 * Answers the questions the Box GBM / dma-buf stack has been guessing at:
 *   - which GPU/DMA device nodes this process may open (KGSL, dma_heap, ion, DRM)
 *   - which AHardwareBuffer formats x usages can be allocated, and with what stride
 *   - whether the buffer's first native-handle fd is a real dma-buf (fdinfo exp_name), its size, identity, mmap
 *   - whether the CPU view (AHardwareBuffer_lock) and the dma-buf mmap view agree: i.e. whether the layout is
 *     really LINEAR with stride*bpp rows (a tiled/UBWC layout shows up as MISMATCH)
 *   - what DMA_BUF_IOCTL_SYNC / EXPORT_SYNC_FILE do on that dma-buf (is there implicit sync?)
 *   - Android EGL: vendor, extensions, EGLImage from an AHardwareBuffer, GPU write -> native fence -> CPU read
 *   - Android Vulkan: device, driver, external-memory extensions and format properties
 *
 * It only reads hardware capabilities. Nothing personal is collected. Everything is dlopen()ed so it compiles
 * with plain clang on the device (Vulkan part needs the vulkan-headers package; it is skipped without it).
 * Build: clang -O1 -o box-probe box-probe.c -ldl      Run: ./box-probe
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/sysmacros.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#if defined(__has_include)
#if __has_include(<vulkan/vulkan.h>)
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#define HAVE_VK 1
#endif
#endif

/* ---------- tiny reporting helpers ---------- */
static int fails;
static void sec(const char *t) { printf("\n=== %s ===\n", t); }
static void ok(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void ok(const char *fmt, ...) { va_list a; va_start(a, fmt); printf("  ok    "); vprintf(fmt, a); printf("\n"); va_end(a); }
static void no(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void no(const char *fmt, ...) { va_list a; va_start(a, fmt); printf("  FAIL  "); vprintf(fmt, a); printf("\n"); va_end(a); fails++; }
static void info(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void info(const char *fmt, ...) { va_list a; va_start(a, fmt); printf("        "); vprintf(fmt, a); printf("\n"); va_end(a); }
#include <stdarg.h>

static void cat_file(const char *path, const char *label) {
    FILE *f = fopen(path, "r");
    if (!f) { info("%s: not readable (%s)", label, strerror(errno)); return; }
    char b[256];
    if (fgets(b, sizeof b, f)) { b[strcspn(b, "\n")] = 0; info("%s: %s", label, b); }
    fclose(f);
}

/* ---------- 1. device nodes ---------- */
static void probe_nodes(void) {
    sec("1. device nodes this process can open");
    const char *nodes[] = { "/dev/kgsl-3d0", "/dev/dma_heap/system", "/dev/dma_heap/system-uncached", "/dev/dma_heap/qcom,system",
        "/dev/dma_heap/qcom,system-uncached", "/dev/ion", "/dev/dri/renderD128", "/dev/dri/card0", "/dev/dri/card1", "/dev/mdss", NULL };
    for (int i = 0; nodes[i]; i++) {
        struct stat st;
        if (stat(nodes[i], &st) != 0) { info("%-36s absent (%s)", nodes[i], strerror(errno)); continue; }
        int fd = open(nodes[i], O_RDWR | O_CLOEXEC);
        if (fd >= 0) { ok("%-36s exists, open(O_RDWR) works (mode %o, rdev %u:%u)", nodes[i], st.st_mode & 07777, major(st.st_rdev), minor(st.st_rdev)); close(fd); }
        else info("%-36s exists, open(O_RDWR) denied: %s (mode %o)", nodes[i], strerror(errno), st.st_mode & 07777);
    }
    cat_file("/sys/class/kgsl/kgsl-3d0/gpu_model", "kgsl gpu_model");
    cat_file("/sys/class/kgsl/kgsl-3d0/gpuclk", "kgsl gpuclk");
    cat_file("/sys/class/kgsl/kgsl-3d0/devfreq/cur_freq", "kgsl devfreq cur_freq");
    cat_file("/proc/self/attr/current", "SELinux context of this process");
}

/* ---------- 2. AHardwareBuffer ---------- */
struct desc { uint32_t width, height, layers, format; uint64_t usage; uint32_t stride, rfu0; uint64_t rfu1; };
struct rect { int32_t l, t, r, b; };
static int (*AHB_allocate)(const struct desc *, void **);
static void (*AHB_describe)(const void *, struct desc *);
static void (*AHB_release)(void *);
static int (*AHB_send)(const void *, int);
static int (*AHB_lock)(void *, uint64_t, int32_t, const struct rect *, void **);
static int (*AHB_unlock)(void *, int32_t *);
static int (*AHB_supported)(const struct desc *);

#define U_CPU_R_OFTEN 0x3ull
#define U_CPU_W_OFTEN 0x30ull
#define U_CPU_R_RARE 0x2ull
#define U_CPU_W_RARE 0x20ull
#define U_GPU_SAMPLED 0x100ull
#define U_GPU_COLOR 0x200ull
#define U_BOX (U_CPU_R_OFTEN | U_CPU_W_OFTEN | U_GPU_SAMPLED | U_GPU_COLOR) /* what BoxApp allocates today */

/* dma-buf ioctls, declared here because older NDK headers lack some. */
struct dma_buf_sync { uint64_t flags; };
struct dma_buf_export_sync_file { uint32_t flags; int32_t fd; };
#define DMABUF_IOCTL_SYNC _IOW('b', 0, struct dma_buf_sync)
#define DMABUF_IOCTL_EXPORT_SYNC_FILE _IOWR('b', 2, struct dma_buf_export_sync_file)
#define SYNC_READ 1ull
#define SYNC_WRITE 2ull
#define SYNC_START 0ull
#define SYNC_END 4ull

static int load_ahb(void) {
    void *h = dlopen("libandroid.so", RTLD_NOW);
    if (!h) { no("libandroid.so cannot be loaded (%s): not an Android process", dlerror()); return 0; }
    *(void **)&AHB_allocate = dlsym(h, "AHardwareBuffer_allocate");
    *(void **)&AHB_describe = dlsym(h, "AHardwareBuffer_describe");
    *(void **)&AHB_release = dlsym(h, "AHardwareBuffer_release");
    *(void **)&AHB_send = dlsym(h, "AHardwareBuffer_sendHandleToUnixSocket");
    *(void **)&AHB_lock = dlsym(h, "AHardwareBuffer_lock");
    *(void **)&AHB_unlock = dlsym(h, "AHardwareBuffer_unlock");
    *(void **)&AHB_supported = dlsym(h, "AHardwareBuffer_isSupported");
    if (!AHB_allocate || !AHB_describe || !AHB_release || !AHB_send) { no("AHardwareBuffer symbols missing"); return 0; }
    return 1;
}

/* Same trick the compositor uses (wayland/src/hw/ffi.rs): send the buffer's handle to ourselves, collect the fds. */
static int handle_fds(void *ahb, int *fds, int max, int *payload) {
    int sv[2], n = 0;
    *payload = 0;
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) return 0;
    int rc = AHB_send(ahb, sv[0]);
    close(sv[0]);
    if (rc == 0) {
        for (int first = 1; ; first = 0) {
            char data[1024], ctl[512];
            struct iovec iov = { data, sizeof data };
            struct msghdr m; memset(&m, 0, sizeof m);
            m.msg_iov = &iov; m.msg_iovlen = 1; m.msg_control = ctl; m.msg_controllen = sizeof ctl;
            ssize_t r = recvmsg(sv[1], &m, first ? 0 : MSG_DONTWAIT);
            if (r <= 0) break;
            *payload += (int)r;
            for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
                if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                    int cnt = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
                    for (int i = 0; i < cnt; i++) { int fd; memcpy(&fd, CMSG_DATA(c) + i * sizeof fd, sizeof fd); if (n < max) fds[n++] = fd; else close(fd); }
                }
        }
    }
    close(sv[1]);
    return n;
}

static int bpp_of(uint32_t fmt) {
    switch (fmt) { case 1: case 2: case 0x2b: return 4; case 3: return 3; case 4: return 2; case 0x16: return 8; default: return 0; }
}

static void fdinfo(int fd) {
    struct stat st;
    char link[128] = "?", p[64];
    snprintf(p, sizeof p, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(p, link, sizeof link - 1); if (n > 0) link[n] = 0;
    if (fstat(fd, &st) == 0) info("fd %d -> %s  (st_dev %llu, st_ino %llu)", fd, link, (unsigned long long)st.st_dev, (unsigned long long)st.st_ino);
    int d = dup(fd);
    struct stat s2;
    if (d >= 0 && fstat(d, &s2) == 0) {
        if (s2.st_dev == st.st_dev && s2.st_ino == st.st_ino) ok("identity (dev,ino) is the same after dup()"); else no("identity changed after dup()");
        close(d);
    }
    snprintf(p, sizeof p, "/proc/self/fdinfo/%d", fd);
    FILE *f = fopen(p, "r");
    if (!f) { info("fdinfo unreadable: %s", strerror(errno)); }
    else { char l[200]; while (fgets(l, sizeof l, f)) { l[strcspn(l, "\n")] = 0; if (!strncmp(l, "size", 4) || !strncmp(l, "exp_name", 8) || !strncmp(l, "name", 4) || !strncmp(l, "count", 5)) info("fdinfo %s", l); } fclose(f); }
    off_t sz = lseek(fd, 0, SEEK_END);
    info("lseek(SEEK_END) size: %lld", (long long)sz);
}

static void sync_ioctls(int fd) {
    struct dma_buf_sync s = { SYNC_START | SYNC_READ };
    int r = ioctl(fd, DMABUF_IOCTL_SYNC, &s);
    if (r == 0) { ok("DMA_BUF_IOCTL_SYNC works (it is a dma-buf)"); s.flags = SYNC_END | SYNC_READ; ioctl(fd, DMABUF_IOCTL_SYNC, &s); }
    else no("DMA_BUF_IOCTL_SYNC: %s (not a dma-buf, or the kernel/SELinux refuses)", strerror(errno));
    struct dma_buf_export_sync_file e = { (uint32_t)SYNC_READ, -1 };
    r = ioctl(fd, DMABUF_IOCTL_EXPORT_SYNC_FILE, &e);
    if (r == 0) {
        struct pollfd p = { e.fd, POLLIN, 0 };
        int pr = poll(&p, 1, 0);
        ok("DMA_BUF_IOCTL_EXPORT_SYNC_FILE works: returned a sync_file (%s right now)", pr > 0 ? "already signalled, i.e. nothing pending" : "still pending");
        close(e.fd);
    } else info("DMA_BUF_IOCTL_EXPORT_SYNC_FILE: %s  (no implicit-sync export on this buffer/kernel)", strerror(errno));
}

/* CPU view (lock) vs dma-buf mmap view: are rows really stride*bpp apart? */
static void layout_check(void *ahb, int fd, const struct desc *d) {
    int bpp = bpp_of(d->format);
    if (!bpp || !AHB_lock || !AHB_unlock) { info("layout check skipped (format %u has no simple bpp, or no lock API)", d->format); return; }
    size_t pitch = (size_t)d->stride * bpp;
    void *cpu = NULL;
    struct rect all = { 0, 0, (int32_t)d->width, (int32_t)d->height };
    int rc = AHB_lock(ahb, U_CPU_W_OFTEN, -1, &all, &cpu);
    if (rc != 0 || !cpu) { info("AHardwareBuffer_lock(write) refused (rc %d): CPU cannot touch this layout", rc); return; }
    int rows = d->height < 4 ? (int)d->height : 4;
    for (int r = 0; r < rows; r++) memset((char *)cpu + r * pitch, 0x10 + r, bpp);   /* first pixel of each row */
    AHB_unlock(ahb, NULL);
    off_t sz = lseek(fd, 0, SEEK_END);
    if (sz <= 0 || (size_t)sz < pitch * rows) { info("dma-buf too small (%lld) for %d rows of %zu bytes: layout is not plain linear", (long long)sz, rows, pitch); return; }
    unsigned char *map = mmap(NULL, (size_t)sz, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) { info("mmap of the dma-buf failed: %s", strerror(errno)); return; }
    struct dma_buf_sync s = { SYNC_START | SYNC_READ };
    ioctl(fd, DMABUF_IOCTL_SYNC, &s);
    int match = 1;
    for (int r = 0; r < rows; r++) if (map[r * pitch] != 0x10 + r) match = 0;
    s.flags = SYNC_END | SYNC_READ; ioctl(fd, DMABUF_IOCTL_SYNC, &s);
    munmap(map, (size_t)sz);
    if (match) ok("LINEAR VERIFIED: CPU lock and dma-buf mmap agree, rows are %zu bytes apart (stride %u px x %d B)", pitch, d->stride, bpp);
    else no("LAYOUT MISMATCH: dma-buf rows are not at stride*bpp. The buffer is tiled/compressed (UBWC?) - advertising LINEAR would be wrong");
}

static const char *fmt_name(uint32_t f) {
    switch (f) { case 1: return "R8G8B8A8"; case 2: return "R8G8B8X8"; case 3: return "R8G8B8"; case 4: return "R5G6B5"; case 0x16: return "R16G16B16A16F";
        case 0x2b: return "R10G10B10A2"; case 0x23: return "Y8Cb8Cr8_420"; default: return "?"; }
}

static void try_buffer(uint32_t fmt, uint64_t usage, uint32_t w, uint32_t h, const char *ulabel, int deep) {
    struct desc d = { w, h, 1, fmt, usage, 0, 0, 0 };
    char head[160];
    snprintf(head, sizeof head, "%-13s %4ux%-4u %-22s", fmt_name(fmt), w, h, ulabel);
    if (AHB_supported) { int s = AHB_supported(&d); if (s != 1) { printf("  --    %s isSupported()=%d\n", head, s); if (!deep) return; } }
    void *ahb = NULL;
    int rc = AHB_allocate(&d, &ahb);
    if (rc != 0 || !ahb) { printf("  --    %s allocate failed (rc %d)\n", head, rc); return; }
    struct desc got; memset(&got, 0, sizeof got);
    AHB_describe(ahb, &got);
    printf("  ok    %s allocated: stride %u px (%u B/row), format %u, usage 0x%llx\n", head, got.stride, got.stride * (bpp_of(fmt) ? bpp_of(fmt) : 0), got.format, (unsigned long long)got.usage);
    if (deep) {
        int fds[8], payload;
        int n = handle_fds(ahb, fds, 8, &payload);
        info("native handle: %d fd(s), %d bytes of payload", n, payload);
        if (n > 0) {
            fdinfo(fds[0]);
            sync_ioctls(fds[0]);
            layout_check(ahb, fds[0], &got);
            for (int i = 0; i < n; i++) close(fds[i]);
        } else no("no fd in the native handle");
    }
    AHB_release(ahb);
}

static void probe_ahb(void) {
    sec("2. AHardwareBuffer");
    if (!load_ahb()) return;
    info("isSupported(): %s", AHB_supported ? "available" : "not available (API < 29)");
    info("--- the buffer BoxApp allocates today (RGBA8888, usage 0x%llx), 1280x800, in depth ---", (unsigned long long)U_BOX);
    try_buffer(1, U_BOX, 1280, 800, "BOX (cpu+gpu)", 1);
    info("--- format x usage matrix, 1280x800 ---");
    static const uint32_t fmts[] = { 1, 2, 3, 4, 0x2b, 0x16, 0x23 };
    struct { uint64_t u; const char *n; } us[] = {
        { U_BOX, "cpu+gpu (BOX)" }, { U_GPU_SAMPLED | U_GPU_COLOR, "gpu only" },
        { U_GPU_SAMPLED | U_GPU_COLOR | U_CPU_R_RARE | U_CPU_W_RARE, "gpu + cpu rarely" }, { U_CPU_R_OFTEN | U_CPU_W_OFTEN, "cpu only" } };
    for (unsigned i = 0; i < sizeof fmts / sizeof *fmts; i++)
        for (unsigned j = 0; j < 4; j++) try_buffer(fmts[i], us[j].u, 1280, 800, us[j].n, 0);
    info("--- layout of the GPU-only / rare-CPU variants (is it still linear?) ---");
    try_buffer(1, U_GPU_SAMPLED | U_GPU_COLOR, 1280, 800, "gpu only", 1);
    try_buffer(1, U_GPU_SAMPLED | U_GPU_COLOR | U_CPU_R_RARE | U_CPU_W_RARE, 1280, 800, "gpu + cpu rarely", 1);
    info("--- stride alignment (RGBA8888, BOX usage) ---");
    static const uint32_t widths[] = { 1, 100, 1000, 1001, 1280, 1920, 2560, 3200 };
    for (unsigned i = 0; i < sizeof widths / sizeof *widths; i++) {
        struct desc d = { widths[i], 64, 1, 1, U_BOX, 0, 0, 0 }, g; void *a = NULL; memset(&g, 0, sizeof g);
        if (AHB_allocate(&d, &a) == 0 && a) { AHB_describe(a, &g); info("width %4u -> stride %u px", widths[i], g.stride); AHB_release(a); }
        else info("width %4u -> allocation failed", widths[i]);
    }
    info("--- size limits (RGBA8888, BOX usage; each is freed at once) ---");
    static const uint32_t sizes[][2] = { { 1920, 1200 }, { 2560, 1600 }, { 3200, 2000 }, { 3840, 2400 }, { 4096, 4096 }, { 8192, 8192 } };
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; i++) try_buffer(1, U_BOX, sizes[i][0], sizes[i][1], "BOX", 0);
}

/* ---------- 3. EGL / GLES ---------- */
typedef void *EGLDisplay; typedef void *EGLConfig; typedef void *EGLContext; typedef void *EGLImage; typedef void *EGLSync; typedef void *EGLClientBuffer;
typedef int32_t EGLint; typedef unsigned EGLBoolean;
static int has_ext(const char *list, const char *e) {
    size_t n = strlen(e);
    for (const char *p = list; p && (p = strstr(p, e)); p += n) if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0)) return 1;
    return 0;
}
static void probe_egl(void) {
    sec("3. Android EGL / GLES");
    void *egl = dlopen("libEGL.so", RTLD_NOW), *gles = dlopen("libGLESv2.so", RTLD_NOW);
    if (!egl || !gles) { no("libEGL/libGLESv2 not loadable"); return; }
    EGLDisplay (*eglGetDisplay)(void *) = dlsym(egl, "eglGetDisplay");
    EGLBoolean (*eglInitialize)(EGLDisplay, EGLint *, EGLint *) = dlsym(egl, "eglInitialize");
    const char *(*eglQueryString)(EGLDisplay, EGLint) = dlsym(egl, "eglQueryString");
    EGLBoolean (*eglBindAPI)(unsigned) = dlsym(egl, "eglBindAPI");
    EGLBoolean (*eglChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *) = dlsym(egl, "eglChooseConfig");
    EGLContext (*eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *) = dlsym(egl, "eglCreateContext");
    EGLBoolean (*eglMakeCurrent)(EGLDisplay, void *, void *, EGLContext) = dlsym(egl, "eglMakeCurrent");
    void *(*eglGetProcAddress)(const char *) = dlsym(egl, "eglGetProcAddress");
    if (!eglGetDisplay || !eglInitialize || !eglQueryString || !eglGetProcAddress) { no("EGL entry points missing"); return; }
    EGLDisplay dpy = eglGetDisplay(NULL);
    EGLint maj = 0, min = 0;
    if (!eglInitialize(dpy, &maj, &min)) { no("eglInitialize failed"); return; }
    const char *ext = eglQueryString(dpy, 0x3055), *cext = eglQueryString(NULL, 0x3055);
    ok("EGL %d.%d  vendor: %s  version string: %s", maj, min, eglQueryString(dpy, 0x3053), eglQueryString(dpy, 0x3054));
    char all[16384]; snprintf(all, sizeof all, "%s %s", ext ? ext : "", cext ? cext : "");
    const char *want[] = { "EGL_ANDROID_get_native_client_buffer", "EGL_KHR_image_base", "EGL_ANDROID_image_native_buffer", "EGL_EXT_image_dma_buf_import",
        "EGL_EXT_image_dma_buf_import_modifiers", "EGL_ANDROID_native_fence_sync", "EGL_KHR_fence_sync", "EGL_KHR_wait_sync", "EGL_KHR_surfaceless_context",
        "EGL_MESA_image_dma_buf_export", "EGL_EXT_device_drm", "EGL_EXT_platform_base", NULL };
    for (int i = 0; want[i]; i++) { if (has_ext(all, want[i])) ok("%s", want[i]); else info("absent: %s", want[i]); }

    if (!eglBindAPI || !eglChooseConfig || !eglCreateContext || !eglMakeCurrent) return;
    eglBindAPI(0x30A0);
    EGLint ca[] = { 0x3040, 4, 0x3038 }, nc = 0; EGLConfig cfg = NULL;
    if (!eglChooseConfig(dpy, ca, &cfg, 1, &nc) || nc < 1) { no("no ES2 config"); return; }
    EGLint xa[] = { 0x3098, 2, 0x3038 };
    EGLContext ctx = eglCreateContext(dpy, cfg, NULL, xa);
    if (!ctx || !eglMakeCurrent(dpy, NULL, NULL, ctx)) { info("could not make a surfaceless ES2 context current: renderer string and fence test skipped"); return; }
    const unsigned char *(*glGetString)(unsigned) = dlsym(gles, "glGetString");
    ok("GL vendor: %s | renderer: %s | version: %s", glGetString(0x1F00), glGetString(0x1F01), glGetString(0x1F02));

    /* GPU writes into an AHardwareBuffer through EGLImage; fence; CPU reads it back. */
    EGLClientBuffer (*getCB)(const void *) = eglGetProcAddress("eglGetNativeClientBufferANDROID");
    EGLImage (*createImage)(EGLDisplay, EGLContext, unsigned, EGLClientBuffer, const EGLint *) = eglGetProcAddress("eglCreateImageKHR");
    void (*targetTex)(unsigned, EGLImage) = eglGetProcAddress("glEGLImageTargetTexture2DOES");
    EGLSync (*createSync)(EGLDisplay, unsigned, const EGLint *) = eglGetProcAddress("eglCreateSyncKHR");
    EGLint (*dupFence)(EGLDisplay, EGLSync) = eglGetProcAddress("eglDupNativeFenceFDANDROID");
    EGLint (*waitSync)(EGLDisplay, EGLSync, EGLint, uint64_t) = eglGetProcAddress("eglClientWaitSyncKHR");
    void (*glGenTextures)(int, unsigned *) = dlsym(gles, "glGenTextures"); void (*glBindTexture)(unsigned, unsigned) = dlsym(gles, "glBindTexture");
    void (*glGenFramebuffers)(int, unsigned *) = dlsym(gles, "glGenFramebuffers"); void (*glBindFramebuffer)(unsigned, unsigned) = dlsym(gles, "glBindFramebuffer");
    void (*glFramebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int) = dlsym(gles, "glFramebufferTexture2D");
    unsigned (*glCheckFramebufferStatus)(unsigned) = dlsym(gles, "glCheckFramebufferStatus");
    void (*glClearColor)(float, float, float, float) = dlsym(gles, "glClearColor"); void (*glClear)(unsigned) = dlsym(gles, "glClear");
    void (*glFlush)(void) = dlsym(gles, "glFlush"); void (*glFinish)(void) = dlsym(gles, "glFinish");
    if (!getCB || !createImage || !targetTex || !AHB_allocate) { info("GPU-write test skipped (needs EGL_ANDROID_get_native_client_buffer + image_base)"); return; }
    struct desc d = { 256, 256, 1, 1, U_BOX, 0, 0, 0 }; void *ahb = NULL;
    if (AHB_allocate(&d, &ahb) != 0) { no("test buffer allocation failed"); return; }
    EGLint ia[] = { 0x30D2, 1, 0x3038 };
    EGLImage img = createImage(dpy, NULL, 0x3140, getCB(ahb), ia);
    if (!img) { no("eglCreateImageKHR(EGL_NATIVE_BUFFER_ANDROID) failed: the compositor's import path would draw nothing"); AHB_release(ahb); return; }
    ok("eglCreateImageKHR from an AHardwareBuffer works");
    unsigned tex = 0, fbo = 0;
    glGenTextures(1, &tex); glBindTexture(0x0DE1, tex); targetTex(0x0DE1, img);
    glGenFramebuffers(1, &fbo); glBindFramebuffer(0x8D40, fbo); glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, tex, 0);
    unsigned st = glCheckFramebufferStatus(0x8D40);
    if (st != 0x8CD5) { no("the AHardwareBuffer is not renderable as a framebuffer (status 0x%x)", st); AHB_release(ahb); return; }
    ok("GPU can render into the AHardwareBuffer (framebuffer complete)");
    glClearColor(0.2f, 0.4f, 0.6f, 1.0f); glClear(0x4000);
    EGLSync sync = createSync ? createSync(dpy, 0x3144, NULL) : NULL;     /* EGL_SYNC_NATIVE_FENCE_ANDROID */
    glFlush();
    int fence = (sync && dupFence) ? dupFence(dpy, sync) : -1;
    if (fence >= 0) { struct pollfd p = { fence, POLLIN, 0 }; ok("native fence fd %d obtained after the clear (%s at once)", fence, poll(&p, 1, 0) > 0 ? "signalled" : "still pending"); }
    else no("no native fence fd (EGL_ANDROID_native_fence_sync unusable): explicit sync would need another route");
    int fds[8], payload, n = handle_fds(ahb, fds, 8, &payload);
    if (n > 0) { info("implicit sync, asked right after the GPU write, before waiting:"); sync_ioctls(fds[0]); }
    glFinish();
    if (sync && waitSync) waitSync(dpy, sync, 1, 1000000000ull);
    if (fence >= 0) close(fence);
    void *cpu = NULL; struct rect whole = { 0, 0, 256, 256 };
    if (AHB_lock && AHB_lock(ahb, U_CPU_R_OFTEN, -1, &whole, &cpu) == 0 && cpu) {
        unsigned char *p = cpu;
        if (p[0] == 51 && p[1] == 102 && p[2] == 153 && p[3] == 255) ok("GPU write is visible to the CPU after glFinish: bytes R,G,B,A = %u,%u,%u,%u (memory order RGBA confirmed)", p[0], p[1], p[2], p[3]);
        else no("GPU write NOT seen by the CPU as expected: first pixel bytes %u,%u,%u,%u (expected 51,102,153,255)", p[0], p[1], p[2], p[3]);
        AHB_unlock(ahb, NULL);
    } else info("CPU lock for readback refused");
    if (n > 0) { fdinfo(fds[0]); for (int i = 0; i < n; i++) close(fds[i]); }
    AHB_release(ahb);
}

/* ---------- 4. Vulkan ---------- */
#ifdef HAVE_VK
static void probe_vk(void) {
    sec("4. Android Vulkan (the system driver; Turnip is separate)");
    void *lib = dlopen("libvulkan.so", RTLD_NOW);
    if (!lib) { no("libvulkan.so not loadable"); return; }
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    PFN_vkCreateInstance ci = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "box-probe", 1, "none", 1, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &ai, 0, NULL, 0, NULL };
    VkInstance inst;
    if (ci(&ici, NULL, &inst) != VK_SUCCESS) { no("vkCreateInstance failed"); return; }
    PFN_vkEnumeratePhysicalDevices en = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties2 gp2 = (PFN_vkGetPhysicalDeviceProperties2)gipa(inst, "vkGetPhysicalDeviceProperties2");
    PFN_vkEnumerateDeviceExtensionProperties ee = (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");
    PFN_vkGetPhysicalDeviceImageFormatProperties2 gif = (PFN_vkGetPhysicalDeviceImageFormatProperties2)gipa(inst, "vkGetPhysicalDeviceImageFormatProperties2");
    uint32_t n = 0; en(inst, &n, NULL);
    if (!n) { no("no Vulkan physical devices"); return; }
    VkPhysicalDevice pd[4]; if (n > 4) n = 4; en(inst, &n, pd);
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceDriverProperties drv = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
        VkPhysicalDeviceProperties2 p = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &drv };
        gp2(pd[i], &p);
        ok("device %u: %s | vendor 0x%x | api %u.%u.%u | driverVersion 0x%x", i, p.properties.deviceName, p.properties.vendorID,
           VK_VERSION_MAJOR(p.properties.apiVersion), VK_VERSION_MINOR(p.properties.apiVersion), VK_VERSION_PATCH(p.properties.apiVersion), p.properties.driverVersion);
        if (p.properties.apiVersion >= VK_API_VERSION_1_2) info("driver: %s | %s | conformance %u.%u", drv.driverName, drv.driverInfo, drv.conformanceVersion.major, drv.conformanceVersion.minor);
        uint32_t ne = 0; ee(pd[i], NULL, &ne, NULL);
        VkExtensionProperties *ex = calloc(ne, sizeof *ex); ee(pd[i], NULL, &ne, ex);
        const char *want[] = { "VK_ANDROID_external_memory_android_hardware_buffer", "VK_EXT_external_memory_dma_buf", "VK_KHR_external_memory_fd",
            "VK_EXT_image_drm_format_modifier", "VK_KHR_external_semaphore_fd", "VK_KHR_external_fence_fd", "VK_EXT_queue_family_foreign",
            "VK_EXT_external_memory_host", "VK_KHR_timeline_semaphore", "VK_KHR_swapchain", NULL };
        for (int w = 0; want[w]; w++) {
            int f = 0; for (uint32_t k = 0; k < ne; k++) if (!strcmp(ex[k].extensionName, want[w])) f = 1;
            if (f) ok("%s", want[w]); else info("absent: %s", want[w]);
        }
        free(ex);
        struct { VkExternalMemoryHandleTypeFlagBits h; const char *n; } hs[] = {
            { VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID, "ANDROID_HARDWARE_BUFFER" }, { VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, "DMA_BUF" } };
        for (int h = 0; h < 2; h++) {
            VkPhysicalDeviceExternalImageFormatInfo ext = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, NULL, hs[h].h };
            VkPhysicalDeviceImageFormatInfo2 fi = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &ext, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D,
                h ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0 };
            VkExternalImageFormatProperties eo = { VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES };
            VkImageFormatProperties2 fo = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &eo };
            VkResult r = gif(pd[i], &fi, &fo);
            if (r == VK_SUCCESS) ok("RGBA8 %s image: features 0x%x, exportable-from 0x%x, compatible 0x%x, max %ux%u", hs[h].n,
                eo.externalMemoryProperties.externalMemoryFeatures, eo.externalMemoryProperties.exportFromImportedHandleTypes, eo.externalMemoryProperties.compatibleHandleTypes,
                fo.imageFormatProperties.maxExtent.width, fo.imageFormatProperties.maxExtent.height);
            else info("RGBA8 %s image with %s tiling: not supported (VkResult %d)", hs[h].n, h ? "LINEAR" : "OPTIMAL", (int)r);
        }
    }
}
#else
static void probe_vk(void) { sec("4. Android Vulkan"); info("skipped: built without vulkan headers (pkg install vulkan-headers, then rebuild)"); }
#endif

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("box-probe 1\n");
    probe_nodes();
    probe_ahb();
    probe_egl();
    probe_vk();
    printf("\n=== summary: %d FAIL line(s). Send the whole output. ===\n", fails);
    return 0;
}

#BOXPROBE_C_END

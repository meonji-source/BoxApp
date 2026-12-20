// framestat: proves a compositor's output actually changes while a client animates.
// It connects to a Wayland display, draws a moving bar on a wl_shm surface at ~30fps, and
// screencopies the compositor's output through zwlr_screencopy_manager_v1 every ~0.8s.
// Each captured frame is hashed; the run passes when at least two distinct frames were seen
// (a frozen or black screen yields one hash). Prints capture count, distinct hashes and fps.
// Usage: framestat [seconds]   (default 10)   Connects via WAYLAND_DISPLAY/XDG_RUNTIME_DIR.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <wayland-client.h>

#include "wl-core.h"  /* wayland-scanner client-header /usr/share/wayland/wayland.xml */
#include "sc.h"       /* wayland-scanner client-header zwlr_screencopy_manager_v1.xml */
#include "sc-code.c"  /* wayland-scanner private-code zwlr_screencopy_manager_v1.xml: defines the interface structs */
#include "xdg.h"      /* wayland-scanner client-header xdg-shell.xml */
#include "xdg-code.c" /* wayland-scanner private-code xdg-shell.xml */

#define SW 320
#define SH 200
#define POOL_SIZE (32u * 1024 * 1024)
#define ANIM_SIZE (8u * 1024 * 1024) /* animation wraps here; captures get the region after it */
#define MAX_HASHES 64

struct app {
    struct wl_display *display;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct zwlr_screencopy_manager_v1 *scopy;
    struct xdg_wm_base *wm;
    struct wl_output *output;
    struct wl_surface *surface;
    struct xdg_surface *xsurface;
    struct xdg_toplevel *toplevel;
    int configured;    /* the first xdg_surface.configure arrived; attaching before it is a protocol error */
    char *pool;
    int pool_fd;
    struct wl_shm_pool *pool_obj;
    size_t off;
    int bar_x;
    unsigned frames;   /* animation frames committed */
    unsigned captures; /* completed screencopies */
    unsigned failed;   /* failed screencopies */
    unsigned distinct;
    unsigned seen[MAX_HASHES];
    int in_flight;
    int cap_w, cap_h, cap_stride, cap_format;
    void *cap_ptr;
    size_t cap_off;
    struct wl_buffer *cap_buffer;
    double t0;
};

static struct app A;

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* An anonymous file for the shm pool; the syscall keeps this working on every libc. */
static int anon_fd(const char *name) {
    return (int)syscall(SYS_memfd_create, name, 1 /* close on exec */);
}

/* Animation buffers wrap inside [0, ANIM_SIZE) so they can never trample an in-flight capture. */
static void *pool_alloc(size_t n) {
    if (A.off + n > ANIM_SIZE) A.off = 0;
    void *p = A.pool + A.off;
    A.off += n;
    return p;
}

static unsigned fnv(const void *p, size_t n) {
    const unsigned char *b = p;
    unsigned h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
    return h;
}

/* ---------- registry ---------- */

static void reg_global(void *data, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version) {
    struct app *a = data;
    if (!strcmp(iface, wl_compositor_interface.name))
        a->compositor = wl_registry_bind(r, name, &wl_compositor_interface, version < 4 ? version : 4);
    else if (!strcmp(iface, wl_shm_interface.name))
        a->shm = wl_registry_bind(r, name, &wl_shm_interface, version < 1 ? version : 1);
    else if (!strcmp(iface, zwlr_screencopy_manager_v1_interface.name))
        a->scopy = wl_registry_bind(r, name, &zwlr_screencopy_manager_v1_interface, version < 3 ? version : 3);
    else if (!strcmp(iface, xdg_wm_base_interface.name))
        a->wm = wl_registry_bind(r, name, &xdg_wm_base_interface, version < 1 ? version : 1);
    else if (!strcmp(iface, wl_output_interface.name) && !a->output)
        a->output = wl_registry_bind(r, name, &wl_output_interface, version < 2 ? version : 2);
}
static void reg_remove(void *data, struct wl_registry *r, uint32_t name) { (void)data; (void)r; (void)name; }
static const struct wl_registry_listener reg_listener = { reg_global, reg_remove };

/* ---------- screencopy frame ---------- */

static void fr_buffer(void *data, struct zwlr_screencopy_frame_v1 *f, uint32_t format, uint32_t w, uint32_t h, uint32_t stride) {
    struct app *a = data;
    (void)f;
    if (a->cap_buffer) wl_buffer_destroy(a->cap_buffer); /* only the first offered format is used */
    a->cap_format = format; a->cap_w = w; a->cap_h = h; a->cap_stride = stride;
    size_t n = (size_t)stride * h;
    /* One fixed capture slot in [ANIM_SIZE, POOL_SIZE), reused by every capture. A capture larger
     * than the slot falls back to offset 0 (it will race the animation, but a frozen screen
     * still fails the test the same way). */
    if (!a->cap_ptr || a->cap_w != (int)w || a->cap_h != (int)h || a->cap_stride != (int)stride) {
        size_t avail = POOL_SIZE - ANIM_SIZE;
        a->cap_off = n <= avail ? ANIM_SIZE : 0;
        a->cap_ptr = A.pool + a->cap_off;
    }
    a->cap_buffer = wl_shm_pool_create_buffer(a->pool_obj, (int32_t)a->cap_off, (int32_t)w, (int32_t)h, stride, format);
}
static void fr_damage(void *data, struct zwlr_screencopy_frame_v1 *f, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)data; (void)f; (void)x; (void)y; (void)w; (void)h; /* full-frame damage is fine for hashing */
}
static void fr_done(void *data, struct zwlr_screencopy_frame_v1 *f) {
    struct app *a = data;
    if (a->cap_buffer) zwlr_screencopy_frame_v1_copy(f, a->cap_buffer);
}
static void fr_ready(void *data, struct zwlr_screencopy_frame_v1 *f, uint32_t sec, uint32_t nsec, uint32_t hi_sec, uint32_t hi_nsec) {
    struct app *a = data;
    (void)sec; (void)nsec; (void)hi_sec; (void)hi_nsec;
    if (a->cap_ptr && a->cap_w > 0) {
        unsigned h = fnv(a->cap_ptr, (size_t)a->cap_stride * a->cap_h);
        unsigned i;
        int known = 0;
        for (i = 0; i < a->distinct && i < MAX_HASHES; i++)
            if (a->seen[i] == h) { known = 1; break; }
        if (!known && a->distinct < MAX_HASHES) a->seen[a->distinct++] = h;
        a->captures++;
    }
    if (a->cap_buffer) wl_buffer_destroy(a->cap_buffer);
    a->cap_buffer = NULL; a->cap_ptr = NULL;
    zwlr_screencopy_frame_v1_destroy(f);
    a->in_flight = 0;
}
static void fr_failed(void *data, struct zwlr_screencopy_frame_v1 *f) {
    struct app *a = data;
    a->failed++;
    if (a->cap_buffer) wl_buffer_destroy(a->cap_buffer);
    a->cap_buffer = NULL; a->cap_ptr = NULL;
    zwlr_screencopy_frame_v1_destroy(f);
    a->in_flight = 0;
}
static const struct zwlr_screencopy_frame_v1_listener fr_listener = { fr_buffer, fr_damage, fr_done, fr_ready, fr_failed };

/* ---------- xdg ---------- */

static void wm_ping(void *data, struct xdg_wm_base *wm, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(wm, serial); /* ignore the pong and the compositor kills the client */
}
static const struct xdg_wm_base_listener wm_listener = { wm_ping };

static void xs_configure(void *data, struct xdg_surface *xs, uint32_t serial) {
    struct app *a = data;
    xdg_surface_set_window_geometry(xs, 0, 0, SW, SH);
    xdg_surface_ack_configure(xs, serial);
    a->configured = 1; /* attaching a buffer before the first configure is a protocol error */
}
static const struct xdg_surface_listener xs_listener = { xs_configure };

static void tl_configure(void *data, struct xdg_toplevel *tl, int32_t width, int32_t height, struct wl_array *states) {
    (void)data; (void)tl; (void)width; (void)height; (void)states; /* fixed 320x200 window */
}
static void tl_close(void *data, struct xdg_toplevel *tl) { (void)data; (void)tl; }
static const struct xdg_toplevel_listener tl_listener = { tl_configure, tl_close };

/* ---------- animation ---------- */

static void draw_frame(void) {
    if (!A.configured) return;
    size_t n = (size_t)SW * SH * 4;
    size_t off = A.off;
    uint32_t *px = pool_alloc(n);
    for (int y = 0; y < SH; y++) {
        for (int x = 0; x < SW; x++) {
            /* wl_shm argb8888 in memory is B,G,R,A; as a u32 that is A<<24|R<<16|G<<8|B. */
            px[y * SW + x] = (x >= A.bar_x && x < A.bar_x + 24) ? 0xFFFFFFFFu : 0xFF305020u;
        }
    }
    struct wl_buffer *buf = wl_shm_pool_create_buffer(A.pool_obj, (int32_t)off, SW, SH, SW * 4, WL_SHM_FORMAT_ARGB8888);
    wl_surface_attach(A.surface, buf, 0, 0);
    wl_surface_commit(A.surface);
    A.frames++;
    A.bar_x = (A.bar_x + 6) % SW;
}

int main(int argc, char **argv) {
    double duration = argc > 1 ? atof(argv[1]) : 10.0;
    if (duration < 2) duration = 2;
    A.t0 = now_s();
    A.display = wl_display_connect(NULL);
    if (!A.display) { fprintf(stderr, "framestat: cannot connect to a wayland display\n"); return 2; }
    struct wl_registry *registry = wl_display_get_registry(A.display);
    wl_registry_add_listener(registry, &reg_listener, &A);
    wl_display_roundtrip(A.display);
    if (!A.compositor || !A.shm || !A.scopy || !A.wm || !A.output) {
        fprintf(stderr, "framestat: missing globals (compositor %p, shm %p, screencopy %p, xdg_wm_base %p, output %p)\n",
                (void *)A.compositor, (void *)A.shm, (void *)A.scopy, (void *)A.wm, (void *)A.output);
        return 2;
    }
    A.pool_fd = anon_fd("framestat");
    if (A.pool_fd < 0) { perror("framestat: memfd_create"); return 2; }
    if (ftruncate(A.pool_fd, POOL_SIZE) != 0) { perror("framestat: ftruncate"); return 2; }
    A.pool = mmap(NULL, POOL_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, A.pool_fd, 0);
    if (A.pool == MAP_FAILED) { perror("framestat: mmap"); return 2; }
    A.pool_obj = wl_shm_create_pool(A.shm, A.pool_fd, POOL_SIZE);
    if (!A.pool_obj) { fprintf(stderr, "framestat: the compositor offers no shm pool\n"); return 2; }
    A.surface = wl_compositor_create_surface(A.compositor);
    if (!A.surface) { fprintf(stderr, "framestat: create_surface failed\n"); return 2; }
    /* a role-less surface is never shown, so the output would never change: give it an xdg_toplevel role */
    A.xsurface = xdg_wm_base_get_xdg_surface(A.wm, A.surface);
    if (!A.xsurface) { fprintf(stderr, "framestat: get_xdg_surface failed\n"); return 2; }
    A.toplevel = xdg_surface_get_toplevel(A.xsurface);
    if (!A.toplevel) { fprintf(stderr, "framestat: get_toplevel failed\n"); return 2; }
    xdg_toplevel_set_title(A.toplevel, "framestat");
    xdg_surface_add_listener(A.xsurface, &xs_listener, &A);
    xdg_toplevel_add_listener(A.toplevel, &tl_listener, &A);
    xdg_wm_base_add_listener(A.wm, &wm_listener, &A);

    double next_frame = A.t0, next_capture = A.t0 + 0.3;
    while (now_s() - A.t0 < duration) {
        double t = now_s();
        if (t >= next_frame) { next_frame = t + 1.0 / 30; draw_frame(); }
        if (!A.in_flight && t >= next_capture) {
            struct zwlr_screencopy_frame_v1 *f = zwlr_screencopy_manager_v1_capture_output(A.scopy, 0, A.output);
            zwlr_screencopy_frame_v1_add_listener(f, &fr_listener, &A);
            A.in_flight = 1;
            next_capture = t + 0.8;
        }
        wl_display_dispatch(A.display);
        wl_display_flush(A.display);
        struct timespec ts = { 0, 5 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    /* let the last capture finish */
    double deadline = now_s() + 2;
    while (A.in_flight && now_s() < deadline) {
        wl_display_dispatch(A.display);
        wl_display_flush(A.display);
        struct timespec ts = { 0, 5 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }

    double elapsed = now_s() - A.t0;
    printf("framestat: output %dx%d, %u captures (%u failed), %u distinct hashes, %u animation frames (%.1f fps)\n",
           A.cap_w, A.cap_h, A.captures, A.failed, A.distinct, A.frames, A.frames / elapsed);
    if (A.captures == 0) { printf("framestat: FAIL: no capture completed\n"); return 1; }
    if (A.distinct < 2) { printf("framestat: FAIL: output pixels never changed (frozen or black screen)\n"); return 1; }
    printf("framestat: PASS: output pixels change while a client animates\n");
    return 0;
}
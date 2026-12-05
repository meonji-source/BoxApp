/* What nested KWin does first: gbm_create_device() on a render node, allocate a buffer with GBM, put an EGL display on the
 * GBM device and draw into the buffer with OpenGL ES. Android has no DRM render node, so this asks which of those steps
 * already work with Mesa's own GBM on top of Zink, using a stand-in file descriptor. libgbm is opened at run time (from
 * LD_LIBRARY_PATH, normally /opt/mesa/lib) so the program builds without it. Each step prints ok or FAIL. */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define W 256
#define H 256
#define FOURCC_ABGR8888 0x34324241u
#define BO_USE_RENDERING (1u << 2)
#define BO_USE_LINEAR (1u << 4)
#define PLATFORM_GBM 0x31D7 /* EGL_PLATFORM_GBM_KHR */

struct gbm_device; struct gbm_bo;
static struct gbm_device *(*gbm_create_device)(int);
static const char *(*gbm_device_get_backend_name)(struct gbm_device *);
static int (*gbm_device_is_format_supported)(struct gbm_device *, uint32_t, uint32_t);
static struct gbm_bo *(*gbm_bo_create)(struct gbm_device *, uint32_t, uint32_t, uint32_t, uint32_t);
static int (*gbm_bo_get_fd)(struct gbm_bo *);
static uint32_t (*gbm_bo_get_stride)(struct gbm_bo *);
static uint64_t (*gbm_bo_get_modifier)(struct gbm_bo *);

#define SYM(n) do { *(void **)&n = dlsym(lib, #n); if (!n) { printf("FAIL libgbm has no %s\n", #n); return 1; } } while (0)

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    void *lib = dlopen("libgbm.so.1", RTLD_NOW);
    if (!lib) { printf("FAIL cannot load libgbm.so.1 (%s)\n  This Mesa was built without GBM, or LD_LIBRARY_PATH lacks /opt/mesa/lib.\n", dlerror()); return 1; }
    SYM(gbm_create_device); SYM(gbm_device_get_backend_name); SYM(gbm_device_is_format_supported);
    SYM(gbm_bo_create); SYM(gbm_bo_get_fd); SYM(gbm_bo_get_stride); SYM(gbm_bo_get_modifier);
    printf("0 libgbm loaded: ok\n");

    const char *node = argc > 1 ? argv[1] : "/dev/null";
    int nodefd = open(node, O_RDWR | O_CLOEXEC);
    printf("1 stand-in node %s: %s\n", node, nodefd >= 0 ? "opened" : "FAIL (cannot open)");
    if (nodefd < 0) return 1;
    struct gbm_device *gbm = gbm_create_device(nodefd);
    if (!gbm) { printf("FAIL gbm_create_device returned NULL (the GBM backend did not accept the fd)\n"); return 2; }
    printf("2 gbm_create_device: ok, backend '%s'\n", gbm_device_get_backend_name(gbm));
    printf("  ABGR8888 with RENDERING|LINEAR: %s\n", gbm_device_is_format_supported(gbm, FOURCC_ABGR8888, BO_USE_RENDERING | BO_USE_LINEAR) ? "supported" : "not supported");

    struct gbm_bo *bo = gbm_bo_create(gbm, W, H, FOURCC_ABGR8888, BO_USE_RENDERING | BO_USE_LINEAR);
    if (!bo) { printf("FAIL gbm_bo_create returned NULL\n"); return 3; }
    int fd = gbm_bo_get_fd(bo); uint32_t stride = gbm_bo_get_stride(bo); uint64_t mod = gbm_bo_get_modifier(bo);
    printf("3 gbm_bo_create: ok (fd %d, stride %u, modifier 0x%llx)\n", fd, stride, (unsigned long long)mod);
    if (fd < 0) { printf("FAIL no dma-buf fd from the buffer\n"); return 3; }

    PFNEGLGETPLATFORMDISPLAYEXTPROC getDisplay = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    const char *ce = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    printf("  EGL_KHR_platform_gbm / EGL_MESA_platform_gbm: %s\n", ce && (strstr(ce, "EGL_KHR_platform_gbm") || strstr(ce, "EGL_MESA_platform_gbm")) ? "yes" : "no");
    EGLDisplay dpy = getDisplay ? getDisplay(PLATFORM_GBM, gbm, NULL) : EGL_NO_DISPLAY;
    if (dpy == EGL_NO_DISPLAY) { printf("FAIL eglGetPlatformDisplay(GBM) (EGL 0x%x)\n", eglGetError()); return 4; }
    EGLint maj, min;
    if (!eglInitialize(dpy, &maj, &min)) { printf("FAIL eglInitialize on the GBM display (EGL 0x%x)\n", eglGetError()); return 4; }
    printf("4 EGL on the GBM device: ok (EGL %d.%d, %s)\n", maj, min, eglQueryString(dpy, EGL_VENDOR));
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ca);
    if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) { printf("FAIL context (EGL 0x%x)\n", eglGetError()); return 5; }
    printf("5 OpenGL renderer: %s\n", glGetString(GL_RENDERER));

    PFNEGLCREATEIMAGEKHRPROC createImage = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC toTexture = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    EGLint a[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_LINUX_DRM_FOURCC_EXT, (EGLint)FOURCC_ABGR8888,
        EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0, EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)stride, EGL_NONE };
    EGLImageKHR img = createImage(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a);
    printf("6 import the GBM buffer as an EGL image: %s (EGL 0x%x)\n", img != EGL_NO_IMAGE_KHR ? "ok" : "FAIL", eglGetError());
    if (img == EGL_NO_IMAGE_KHR) return 6;
    GLuint fbo, tex;
    glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex); toTexture(GL_TEXTURE_2D, img);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    printf("7 framebuffer on the buffer: %s (0x%x)\n", st == GL_FRAMEBUFFER_COMPLETE ? "ok" : "FAIL", st);
    if (st != GL_FRAMEBUFFER_COMPLETE) return 7;
    glViewport(0, 0, W, H); glClearColor(0, 1, 0, 1); glClear(GL_COLOR_BUFFER_BIT); glFinish();
    unsigned char px[4]; glReadPixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    printf("8 pixel read back through OpenGL: %02x %02x %02x %02x\n", px[0], px[1], px[2], px[3]);
    unsigned char *m = mmap(0, (size_t)stride * H, PROT_READ, MAP_SHARED, fd, 0);
    if (m != MAP_FAILED) { size_t o = (size_t)(H / 2) * stride + (W / 2) * 4; printf("9 pixel seen by mapping the dma-buf: %02x %02x %02x %02x\n", m[o], m[o + 1], m[o + 2], m[o + 3]); }
    else printf("9 mapping the dma-buf: not possible here\n");
    if (px[0] == 0 && px[1] == 0xff && px[2] == 0 && px[3] == 0xff) { printf("GBM + EGL + Zink: PASS\n"); return 0; }
    printf("GBM + EGL + Zink: FAIL (unexpected pixels)\n");
    return 8;
}

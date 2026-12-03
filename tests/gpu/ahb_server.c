/* Android side of the zero-copy test: allocate a hardware buffer, hand it to the Linux guest over a unix socket,
 * wait for the guest's GPU to draw into it, then sample it with OpenGL ES and check the colour. */
#include <android/hardware_buffer.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

struct info { int w, h, stride; };

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "ahb.sock";
    setvbuf(stdout, 0, _IOLBF, 0);
    AHardwareBuffer_Desc d = { .width = 1024, .height = 768, .layers = 1, .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
        .usage = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN |
                 AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT };
    AHardwareBuffer *buf = 0;
    int r = AHardwareBuffer_allocate(&d, &buf);
    printf("allocate hardware buffer: %s (%d)\n", r == 0 ? "ok" : "FAIL", r);
    if (r) return 1;
    AHardwareBuffer_Desc got; AHardwareBuffer_describe(buf, &got);
    printf("  %ux%u, stride %u pixels (%u bytes per row)\n", got.width, got.height, got.stride, got.stride * 4);

    /* Fill it from the CPU first, so a wrong view of the memory is not mistaken for the guest's drawing. */
    void *p = 0;
    if (AHardwareBuffer_lock(buf, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, 0, &p) == 0) {
        memset(p, 0x11, (size_t)got.stride * 4 * got.height);
        AHardwareBuffer_unlock(buf, 0);
    } else printf("  CPU lock failed (continuing)\n");

    int ls = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX }; strncpy(a.sun_path, path, sizeof a.sun_path - 1);
    unlink(path);
    if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 1)) { perror("bind/listen"); return 1; }
    chmod(path, 0777);
    printf("waiting for the guest on %s\n", path);
    struct pollfd pf = { ls, POLLIN, 0 };
    if (poll(&pf, 1, 60000) <= 0) { printf("no guest connected\n"); return 1; }
    int c = accept(ls, 0, 0);
    struct info in = { got.width, got.height, got.stride };
    write(c, &in, sizeof in);
    r = AHardwareBuffer_sendHandleToUnixSocket(buf, c);
    printf("send buffer handle: %s (%d)\n", r == 0 ? "ok" : "FAIL", r);
    char done = 0; ssize_t n = read(c, &done, 1);
    printf("guest says: %s\n", n == 1 && done == 'k' ? "drew into the buffer" : "failed or disconnected");

    /* Now look at it through OpenGL ES, the way the compositor would. */
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY); eglInitialize(dpy, 0, 0);
    EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    EGLConfig cfg; EGLint nc = 0; eglChooseConfig(dpy, ca, &cfg, 1, &nc);
    EGLint pa[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    EGLSurface sf = eglCreatePbufferSurface(dpy, cfg, pa);
    EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext cx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, xa);
    if (!nc || sf == EGL_NO_SURFACE || cx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, sf, sf, cx)) { printf("EGL setup failed\n"); return 1; }
    PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC getcb = (void *)eglGetProcAddress("eglGetNativeClientBufferANDROID");
    PFNEGLCREATEIMAGEKHRPROC mk = (void *)eglGetProcAddress("eglCreateImageKHR");
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC tgt = (void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    EGLint ia[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
    EGLImageKHR img = mk(dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, getcb(buf), ia);
    printf("EGLImage from the buffer: %s\n", img == EGL_NO_IMAGE_KHR ? "FAIL" : "ok");
    if (img == EGL_NO_IMAGE_KHR) return 1;
    GLuint tex, fb; glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex); tgt(GL_TEXTURE_2D, img);
    glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    printf("framebuffer on the image: %s (0x%x)\n", st == GL_FRAMEBUFFER_COMPLETE ? "complete" : "INCOMPLETE", st);
    unsigned char px[2][4] = {{0}};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px[0]);
    glReadPixels(got.width - 1, got.height - 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px[1]);
    printf("pixel (0,0): %02x %02x %02x %02x   last pixel: %02x %02x %02x %02x\n", px[0][0], px[0][1], px[0][2], px[0][3], px[1][0], px[1][1], px[1][2], px[1][3]);
    int ok = px[0][0] == 0xff && px[0][1] == 0 && px[0][2] == 0 && px[1][0] == 0xff;
    printf("%s\n", ok ? "ZERO-COPY CHAIN WORKS: the guest's GPU drew, Android's GPU saw it" : (px[0][0] == 0x11 ? "buffer is unchanged: the guest drew somewhere else" : "buffer changed but not to the expected colour (layout or tiling mismatch?)"));
    return ok ? 0 : 2;
}

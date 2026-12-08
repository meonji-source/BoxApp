/* Android side of the "Turnip buffer on Android's screen" test. A desktop compositor running in the Linux system allocates
 * its frames with the Linux GPU driver, not with Android. This receives such a buffer (a dma-buf file descriptor) over a unix
 * socket, imports it into Android's own EGL, and reads the colour the guest drew. If this works, Box can show buffers a
 * desktop allocated itself. */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

struct info { int w, h, stride; uint32_t fourcc; uint64_t modifier; };

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "dmabuf.sock";
    setvbuf(stdout, 0, _IOLBF, 0);
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY); eglInitialize(dpy, 0, 0);
    const char *ex = eglQueryString(dpy, EGL_EXTENSIONS);
    printf("Android EGL: dma-buf import %s, with modifiers %s\n", strstr(ex, "EGL_EXT_image_dma_buf_import ") || strstr(ex, "EGL_EXT_image_dma_buf_import") ? "yes" : "NO",
           strstr(ex, "EGL_EXT_image_dma_buf_import_modifiers") ? "yes" : "no");
    EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    EGLConfig cfg; EGLint nc = 0; eglChooseConfig(dpy, ca, &cfg, 1, &nc);
    EGLint pa[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    EGLSurface sf = eglCreatePbufferSurface(dpy, cfg, pa);
    EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext cx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, xa);
    if (!nc || sf == EGL_NO_SURFACE || cx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, sf, sf, cx)) { printf("EGL setup failed\n"); return 1; }

    int ls = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX }; strncpy(a.sun_path, path, sizeof a.sun_path - 1);
    unlink(path);
    if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 1)) { perror("bind/listen"); return 1; }
    chmod(path, 0777);
    printf("waiting for the guest on %s\n", path);
    struct pollfd pf = { ls, POLLIN, 0 };
    if (poll(&pf, 1, 60000) <= 0) { printf("no guest connected\n"); return 1; }
    int c = accept(ls, 0, 0);

    struct info in; int fd = -1;
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct iovec iov = { &in, sizeof in };
    struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf, .msg_controllen = sizeof cbuf };
    if (recvmsg(c, &mh, 0) != (ssize_t)sizeof in) { printf("FAIL: no buffer description from the guest\n"); return 1; }
    for (struct cmsghdr *m = CMSG_FIRSTHDR(&mh); m; m = CMSG_NXTHDR(&mh, m))
        if (m->cmsg_level == SOL_SOCKET && m->cmsg_type == SCM_RIGHTS) memcpy(&fd, CMSG_DATA(m), sizeof fd);
    printf("received dma-buf fd %d: %dx%d, stride %d, fourcc 0x%x, modifier 0x%llx\n", fd, in.w, in.h, in.stride, in.fourcc, (unsigned long long)in.modifier);
    if (fd < 0) { printf("FAIL: no file descriptor arrived\n"); return 1; }

    PFNEGLCREATEIMAGEKHRPROC mk = (void *)eglGetProcAddress("eglCreateImageKHR");
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC tgt = (void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    EGLint ia[] = { EGL_WIDTH, in.w, EGL_HEIGHT, in.h, EGL_LINUX_DRM_FOURCC_EXT, (EGLint)in.fourcc,
        EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0, EGL_DMA_BUF_PLANE0_PITCH_EXT, in.stride, EGL_NONE };
    EGLImageKHR img = mk(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, ia);
    printf("Android EGL image from the guest's dma-buf: %s (EGL 0x%x)\n", img == EGL_NO_IMAGE_KHR ? "FAIL" : "ok", eglGetError());
    char ack = 'n';
    if (img == EGL_NO_IMAGE_KHR) { write(c, &ack, 1); return 2; }
    GLuint tex, fb; glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex); tgt(GL_TEXTURE_2D, img);
    glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    printf("framebuffer on the image: %s (0x%x)\n", st == GL_FRAMEBUFFER_COMPLETE ? "complete" : "INCOMPLETE", st);
    unsigned char px[2][4] = {{0}};
    glReadPixels(in.w / 2, in.h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px[0]);
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px[1]);
    printf("middle pixel: %02x %02x %02x %02x   corner: %02x %02x %02x %02x\n", px[0][0], px[0][1], px[0][2], px[0][3], px[1][0], px[1][1], px[1][2], px[1][3]);
    int ok = px[0][0] == 0 && px[0][1] == 0xff && px[0][2] == 0;
    ack = ok ? 'k' : 'n'; write(c, &ack, 1);
    printf("%s\n", ok ? "TURNIP BUFFER ON ANDROID WORKS: the guest allocated and drew, Android's GPU saw it" :
        "colour differs from what the guest drew (the buffer was imported, but layout, tiling or caching differ)");
    return ok ? 0 : 3;
}

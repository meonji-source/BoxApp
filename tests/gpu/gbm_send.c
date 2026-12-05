/* Guest side of the "Turnip buffer on Android's screen" test: allocate a buffer with GBM (on Zink), draw green into it with
 * OpenGL ES, then send its dma-buf to Android over a unix socket and wait for the verdict. */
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
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define W 512
#define H 512
#define FOURCC_ABGR8888 0x34324241u
struct gbm_device; struct gbm_bo;
struct info { int w, h, stride; uint32_t fourcc; uint64_t modifier; };

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *sock = argc > 1 ? argv[1] : "/dev/shm/dmabuf.sock";
    void *lib = dlopen("libgbm.so.1", RTLD_NOW);
    if (!lib) { printf("FAIL no libgbm (%s)\n", dlerror()); return 1; }
    struct gbm_device *(*create)(int) = dlsym(lib, "gbm_create_device");
    struct gbm_bo *(*bocreate)(struct gbm_device *, uint32_t, uint32_t, uint32_t, uint32_t) = dlsym(lib, "gbm_bo_create");
    int (*getfd)(struct gbm_bo *) = dlsym(lib, "gbm_bo_get_fd");
    uint32_t (*getstride)(struct gbm_bo *) = dlsym(lib, "gbm_bo_get_stride");
    uint64_t (*getmod)(struct gbm_bo *) = dlsym(lib, "gbm_bo_get_modifier");
    struct gbm_device *gbm = create(open("/dev/null", O_RDWR));
    struct gbm_bo *bo = gbm ? bocreate(gbm, W, H, FOURCC_ABGR8888, (1u << 2) | (1u << 4)) : NULL;
    if (!bo) { printf("FAIL cannot allocate a GBM buffer\n"); return 1; }
    int fd = getfd(bo); uint32_t stride = getstride(bo);
    PFNEGLGETPLATFORMDISPLAYEXTPROC getDisplay = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay dpy = getDisplay(0x31D7, gbm, NULL);
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, NULL, NULL)) { printf("FAIL EGL on GBM\n"); return 1; }
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ca);
    if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) { printf("FAIL context\n"); return 1; }
    PFNEGLCREATEIMAGEKHRPROC mk = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC tgt = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    EGLint a[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_LINUX_DRM_FOURCC_EXT, (EGLint)FOURCC_ABGR8888,
        EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0, EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)stride, EGL_NONE };
    EGLImageKHR img = mk(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a);
    GLuint fbo, tex;
    glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex); tgt(GL_TEXTURE_2D, img);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { printf("FAIL framebuffer\n"); return 1; }
    glViewport(0, 0, W, H); glClearColor(0, 1, 0, 1); glClear(GL_COLOR_BUFFER_BIT); glFinish();
    printf("drew green into a GBM buffer (fd %d, stride %u)\n", fd, stride);

    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un ad = { .sun_family = AF_UNIX }; strncpy(ad.sun_path, sock, sizeof ad.sun_path - 1);
    if (connect(s, (struct sockaddr *)&ad, sizeof ad)) { perror("connect to Android"); return 1; }
    struct info in = { W, H, (int)stride, FOURCC_ABGR8888, getmod(bo) };
    char cbuf[CMSG_SPACE(sizeof(int))] = {0};
    struct iovec iov = { &in, sizeof in };
    struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf, .msg_controllen = sizeof cbuf };
    struct cmsghdr *m = CMSG_FIRSTHDR(&mh);
    m->cmsg_level = SOL_SOCKET; m->cmsg_type = SCM_RIGHTS; m->cmsg_len = CMSG_LEN(sizeof(int)); memcpy(CMSG_DATA(m), &fd, sizeof fd);
    if (sendmsg(s, &mh, 0) < 0) { perror("sendmsg"); return 1; }
    char ack = 0; ssize_t n = read(s, &ack, 1);
    printf("Android says: %s\n", n == 1 && ack == 'k' ? "it sees the green" : "it could not show the buffer");
    return ack == 'k' ? 0 : 2;
}

/* Headless OpenGL ES check: draw a triangle off screen through Zink and read the pixels back. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#define FAIL(msg) do { printf("OpenGL (Zink): FAIL (%s, EGL 0x%x)\n", msg, eglGetError()); exit(1); } while (0)

static GLuint shader(GLenum kind, const char *src) {
    GLuint s = glCreateShader(kind);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) FAIL("shader did not compile");
    return s;
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    PFNEGLGETPLATFORMDISPLAYEXTPROC getDisplay = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    if (!getDisplay) FAIL("no eglGetPlatformDisplayEXT");
    EGLDisplay dpy = getDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, NULL, NULL)) FAIL("cannot start a surfaceless display");
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attrs);
    if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) FAIL("cannot create a context");

    const char *renderer = (const char *)glGetString(GL_RENDERER);
    printf("Renderer: %s\nVersion: %s\n", renderer, glGetString(GL_VERSION));
    if (!renderer || !strstr(renderer, "zink")) FAIL("renderer is not Zink");

    GLuint fbo, rb;
    glGenRenderbuffers(1, &rb); glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8_OES, 256, 256);
    glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) FAIL("framebuffer incomplete");

    GLuint prog = glCreateProgram();
    glAttachShader(prog, shader(GL_VERTEX_SHADER, "attribute vec2 p; void main() { gl_Position = vec4(p, 0.0, 1.0); }"));
    glAttachShader(prog, shader(GL_FRAGMENT_SHADER, "precision mediump float; void main() { gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0); }"));
    glBindAttribLocation(prog, 0, "p");
    glLinkProgram(prog);
    GLint linked = 0; glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) FAIL("program did not link");
    glUseProgram(prog);

    static const GLfloat tri[] = { -0.5f, -0.5f, 0.5f, -0.5f, 0.0f, 0.5f };
    glViewport(0, 0, 256, 256);
    glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri); glEnableVertexAttribArray(0);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    unsigned char mid[4], corner[4];
    glReadPixels(128, 128, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, mid);
    glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, corner);
    if (glGetError() != GL_NO_ERROR) FAIL("GL error while drawing");
    if (mid[0] != 255 || mid[2] != 0 || corner[0] != 0 || corner[2] != 255) FAIL("wrong pixels");
    printf("OpenGL (Zink): PASS (triangle drawn and read back)\n");
    return 0;
}

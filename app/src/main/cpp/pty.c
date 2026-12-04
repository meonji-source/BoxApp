// A pseudo-terminal for the in-app terminal: opens /dev/ptmx, forks, and runs a command on the slave side
// as a session leader with the pty as its controlling terminal. The Java side reads and writes the master fd.
#define _GNU_SOURCE
#include <jni.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

static char **strings(JNIEnv *env, jobjectArray arr) {
    jsize n = (*env)->GetArrayLength(env, arr);
    char **out = calloc((size_t)n + 1, sizeof(char *));
    if (!out) return NULL;
    for (jsize i = 0; i < n; i++) {
        jstring s = (jstring)(*env)->GetObjectArrayElement(env, arr, i);
        const char *c = (*env)->GetStringUTFChars(env, s, NULL);
        out[i] = c ? strdup(c) : strdup("");
        if (c) (*env)->ReleaseStringUTFChars(env, s, c);
        (*env)->DeleteLocalRef(env, s);
    }
    return out;
}

static void free_strings(char **a) {
    if (!a) return;
    for (char **p = a; *p; p++) free(*p);
    free(a);
}

// Returns {master fd, child pid}, or null if the pty could not be opened.
JNIEXPORT jintArray JNICALL
Java_dev_box_Pty_nativeOpen(JNIEnv *env, jclass cls, jobjectArray jargv, jobjectArray jenvp, jstring jcwd, jint rows, jint cols) {
    int ptm = open("/dev/ptmx", O_RDWR | O_CLOEXEC);
    if (ptm < 0) return NULL;
    char name[64];
    if (grantpt(ptm) != 0 || unlockpt(ptm) != 0 || ptsname_r(ptm, name, sizeof name) != 0) { close(ptm); return NULL; }

    struct termios t;
    if (tcgetattr(ptm, &t) == 0) {
        t.c_iflag |= IUTF8;
        t.c_iflag &= ~(IXON | IXOFF);
        tcsetattr(ptm, TCSANOW, &t);
    }
    struct winsize ws = { (unsigned short)rows, (unsigned short)cols, 0, 0 };
    ioctl(ptm, TIOCSWINSZ, &ws);

    // Everything the child needs is prepared before fork(): only async-signal-safe calls are allowed after it.
    char **argv = strings(env, jargv);
    char **envp = strings(env, jenvp);
    const char *cwd0 = (*env)->GetStringUTFChars(env, jcwd, NULL);
    char *cwd = strdup(cwd0 ? cwd0 : "/");
    if (cwd0) (*env)->ReleaseStringUTFChars(env, jcwd, cwd0);
    if (!argv || !envp || !argv[0]) { free_strings(argv); free_strings(envp); free(cwd); close(ptm); return NULL; }

    pid_t pid = fork();
    if (pid < 0) { free_strings(argv); free_strings(envp); free(cwd); close(ptm); return NULL; }
    if (pid == 0) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        setsid();
        int pts = open(name, O_RDWR);
        if (pts < 0) _exit(126);
        ioctl(pts, TIOCSCTTY, 0);
        dup2(pts, 0); dup2(pts, 1); dup2(pts, 2);
        for (int fd = 3; fd < 1024; fd++) close(fd);
        if (chdir(cwd) != 0) { /* stay where we are */ }
        execve(argv[0], argv, envp);
        _exit(127);
    }
    free_strings(argv); free_strings(envp); free(cwd);

    jintArray res = (*env)->NewIntArray(env, 2);
    jint v[2] = { ptm, (jint)pid };
    (*env)->SetIntArrayRegion(env, res, 0, 2, v);
    return res;
}

JNIEXPORT void JNICALL
Java_dev_box_Pty_nativeResize(JNIEnv *env, jclass cls, jint fd, jint rows, jint cols) {
    struct winsize ws = { (unsigned short)rows, (unsigned short)cols, 0, 0 };
    ioctl(fd, TIOCSWINSZ, &ws);
}

// Blocks until the child ends; returns its exit code (128 + signal if it was killed).
JNIEXPORT jint JNICALL
Java_dev_box_Pty_nativeWait(JNIEnv *env, jclass cls, jint pid) {
    int st = 0;
    while (waitpid((pid_t)pid, &st, 0) < 0) { if (errno != EINTR) return -1; }
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
    return -1;
}

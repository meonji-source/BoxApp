#include <jni.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#ifndef PR_SET_SYSCALL_USER_DISPATCH
#define PR_SET_SYSCALL_USER_DISPATCH 59
#endif
/* Run in a child: Android seccomp can kill the caller with SIGSYS. */
static const char *sud(void) {
    pid_t p = fork();
    if (p == 0) {
        int r = prctl(PR_SET_SYSCALL_USER_DISPATCH, 0, 0, 0, 0);
        _exit(r == 0 ? 0 : (errno == EINVAL ? 2 : 3));
    }
    int st = 0; waitpid(p, &st, 0);
    if (WIFSIGNALED(st)) return "BLOCKED (killed by seccomp)";
    switch (WEXITSTATUS(st)) { case 0: return "AVAILABLE"; case 2: return "kernel unsupported (EINVAL)"; default: return "denied"; }
}
static const char *dev(const char *path) {
    int fd = open(path, O_RDWR);
    if (fd >= 0) { close(fd); return "OPEN OK"; }
    return strerror(errno);
}
JNIEXPORT jstring JNICALL Java_dev_box_MainActivity_probe(JNIEnv *e, jobject o) {
    char buf[512];
    snprintf(buf, sizeof buf,
        "Syscall User Dispatch: %s\n/dev/kgsl-3d0 (Adreno GPU): %s\n/dev/kvm: %s\n",
        sud(), dev("/dev/kgsl-3d0"), dev("/dev/kvm"));
    return (*e)->NewStringUTF(e, buf);
}

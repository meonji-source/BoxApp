#include <jni.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <signal.h>
#include <stddef.h>
#include <time.h>
#include <ucontext.h>
#include <sys/syscall.h>
#include <linux/seccomp.h>
#include <linux/filter.h>
#include <linux/audit.h>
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

static volatile int hits;
static void on_sigsys(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *uc = (ucontext_t *)ctx;
    hits++;
    uc->uc_mcontext.regs[0] = 1234;   /* emulated syscall result goes in x0 */
}
static long now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000L + t.tv_nsec; }

static void child(int fd) {
    char out[400]; int n = 0;
    const int N = 200000;
    long t0 = now_ns();
    for (int i = 0; i < N; i++) syscall(__NR_getppid);
    long native = (now_ns() - t0) / N;
    n += snprintf(out + n, sizeof out - n, "Native syscall: %ld ns/call\n", native);

    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_sigsys; sa.sa_flags = SA_SIGINFO; sigemptyset(&sa.sa_mask);
    if (sigaction(SIGSYS, &sa, NULL)) { n += snprintf(out + n, sizeof out - n, "sigaction failed: %s\n", strerror(errno)); goto done; }
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) { n += snprintf(out + n, sizeof out - n, "no_new_privs failed: %s\n", strerror(errno)); goto done; }
    struct sock_filter f[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_AARCH64, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_getppid, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_fprog prog = { sizeof f / sizeof f[0], f };
    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog)) { n += snprintf(out + n, sizeof out - n, "Seccomp filter install: DENIED (%s)\n", strerror(errno)); goto done; }
    n += snprintf(out + n, sizeof out - n, "Seccomp filter install: OK\n");
    const int M = 100000;
    t0 = now_ns();
    long r = 0;
    for (int i = 0; i < M; i++) r = syscall(__NR_getppid);
    long trapped = (now_ns() - t0) / M;
    n += snprintf(out + n, sizeof out - n, "Trapped syscall: %ld ns/call (handled %d, result %ld)\n", trapped, hits, r);
    n += snprintf(out + n, sizeof out - n, "Trap overhead: ~%ld ns/call\n", trapped - native);
done:
    write(fd, out, n);
    _exit(0);
}
JNIEXPORT jstring JNICALL Java_dev_box_MainActivity_probe2(JNIEnv *e, jobject o) {
    int pf[2]; char buf[512] = {0};
    if (pipe(pf)) return (*e)->NewStringUTF(e, "pipe failed");
    pid_t p = fork();
    if (p == 0) { close(pf[0]); child(pf[1]); }
    close(pf[1]);
    int st = 0; waitpid(p, &st, 0);
    ssize_t k = read(pf[0], buf, sizeof buf - 1); if (k < 0) k = 0; buf[k] = 0; close(pf[0]);
    char res[700];
    if (WIFSIGNALED(st)) snprintf(res, sizeof res, "%sChild killed by signal %d (seccomp trap blocked by Android)\n", buf, WTERMSIG(st));
    else snprintf(res, sizeof res, "%s", buf);
    return (*e)->NewStringUTF(e, res);
}

JNIEXPORT jlong JNICALL Java_dev_box_MainActivity_nativeStat(JNIEnv *e, jobject o, jstring jp, jint n) {
    const char *p = (*e)->GetStringUTFChars(e, jp, 0);
    struct stat st;
    long t0 = now_ns();
    for (int i = 0; i < n; i++) stat(p, &st);
    long r = (now_ns() - t0) / n;
    (*e)->ReleaseStringUTFChars(e, jp, p);
    return r;
}

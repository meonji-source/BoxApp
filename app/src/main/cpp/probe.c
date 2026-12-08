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
#include <stdlib.h>
#include <pthread.h>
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

/* ---- Prototype for replacing proot: translate paths inside the process with a seccomp SIGSYS trap -------------------
 * The filter traps the path system calls; the handler prefixes absolute paths with the root directory and redoes the
 * call through a trampoline whose address range the filter lets through. No ptrace and no tracer process.
 * This measures the cost per call, and shows what survives fork, threads and exec. */
__asm__(
    ".text\n.balign 16\n.global box_tramp\n.type box_tramp,%function\nbox_tramp:\n"
    "mov x8, x0\nmov x0, x1\nmov x1, x2\nmov x2, x3\nmov x3, x4\nmov x4, x5\nmov x5, x6\nsvc #0\nret\n"
    ".global box_tramp_end\nbox_tramp_end:\n");
extern long box_tramp(long nr, long a0, long a1, long a2, long a3, long a4, long a5);
extern char box_tramp_end[];

static char p3root[300];
static size_t p3len;
static volatile long p3calls;
static void p3_sigsys(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *uc = (ucontext_t *)ctx;
    long a[6]; for (int i = 0; i < 6; i++) a[i] = uc->uc_mcontext.regs[i];
    long nr = uc->uc_mcontext.regs[8];
    char buf[512];
    const char *p = (const char *)a[1];            /* openat, newfstatat, faccessat, readlinkat, statx: path is arg 1 */
    if (p && p[0] == '/' && strncmp(p, p3root, p3len) != 0) {
        size_t n = strlen(p);
        if (p3len + n < sizeof buf) { memcpy(buf, p3root, p3len); memcpy(buf + p3len, p, n + 1); a[1] = (long)buf; }
    }
    p3calls++;
    uc->uc_mcontext.regs[0] = box_tramp(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
}

static void p3_install(void) {
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = p3_sigsys; sa.sa_flags = SA_SIGINFO; sigemptyset(&sa.sa_mask);
    sigaction(SIGSYS, &sa, NULL);
    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
    unsigned long lo = (unsigned long)(void *)box_tramp, hi = (unsigned long)(void *)box_tramp_end;
    unsigned ip_off = offsetof(struct seccomp_data, instruction_pointer);
    const int nrs[5] = { __NR_openat, __NR_newfstatat, __NR_faccessat, __NR_readlinkat, __NR_statx };
    struct sock_filter f[16] = {
        /* 0 */ BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
        /* 1 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_AARCH64, 0, 12),
        /* 2 */ BPF_STMT(BPF_LD | BPF_W | BPF_ABS, ip_off + 4),
        /* 3 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned)(lo >> 32), 0, 4),
        /* 4 */ BPF_STMT(BPF_LD | BPF_W | BPF_ABS, ip_off),
        /* 5 */ BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, (unsigned)lo, 0, 2),
        /* 6 */ BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, (unsigned)hi, 1, 0),
        /* 7 */ BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        /* 8 */ BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        /* 9..13 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, nrs[0], 5, 0),
                    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, nrs[1], 4, 0),
                    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, nrs[2], 3, 0),
                    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, nrs[3], 2, 0),
                    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, nrs[4], 1, 0),
        /* 14 */ BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        /* 15 */ BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP),
    };
    struct sock_fprog prog = { 16, f };
    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog)) _exit(90 + (errno & 15));
}

static void *p3_thread(void *arg) {
    struct stat st;
    *(int *)arg = syscall(__NR_newfstatat, AT_FDCWD, "/etc/x", &st, 0);
    return NULL;
}

static void p3_child(int fd) {
    char out[2800]; int n = 0;
    struct stat st;
    char real[400];
    snprintf(real, sizeof real, "%s/etc/x", p3root);
    const int N = 100000;
    long t0 = now_ns();
    for (int i = 0; i < N; i++) syscall(__NR_newfstatat, AT_FDCWD, real, &st, 0);
    long nat = (now_ns() - t0) / N;
    t0 = now_ns();
    for (int i = 0; i < N / 2; i++) { int f = syscall(__NR_openat, AT_FDCWD, real, O_RDONLY, 0); close(f); }
    long natopen = (now_ns() - t0) / (N / 2);
    n += snprintf(out + n, sizeof out - n, "Native: stat %ld ns, open+close %ld ns\n", nat, natopen);

    p3_install();
    n += snprintf(out + n, sizeof out - n, "Filter installed (path calls trapped, translated and redone)\n");
    long r = syscall(__NR_newfstatat, AT_FDCWD, "/etc/x", &st, 0);
    n += snprintf(out + n, sizeof out - n, "Correctness: stat(\"/etc/x\") -> %ld (0 means it found <root>/etc/x); calls handled so far %ld\n", r, (long)p3calls);
    t0 = now_ns();
    for (int i = 0; i < N; i++) syscall(__NR_newfstatat, AT_FDCWD, "/etc/x", &st, 0);
    long tr = (now_ns() - t0) / N;
    t0 = now_ns();
    for (int i = 0; i < N / 2; i++) { int f = syscall(__NR_openat, AT_FDCWD, "/etc/x", O_RDONLY, 0); close(f); }
    long tropen = (now_ns() - t0) / (N / 2);
    n += snprintf(out + n, sizeof out - n, "Translated: stat %ld ns (+%ld), open+close %ld ns (+%ld)\n", tr, tr - nat, tropen, tropen - natopen);
    n += snprintf(out + n, sizeof out - n, "For comparison, proot on this device measured stat about 156000 ns, open+close about 114000 ns\n");

    int tr_thread = -99; pthread_t th;
    if (pthread_create(&th, NULL, p3_thread, &tr_thread) == 0) pthread_join(th, NULL);
    n += snprintf(out + n, sizeof out - n, "Other thread: stat -> %d (0 = filter and handler work in threads)\n", tr_thread);

    pid_t c = fork();
    if (c == 0) { int rr = syscall(__NR_newfstatat, AT_FDCWD, "/etc/x", &st, 0); _exit(rr == 0 ? 0 : 1); }
    int stt = 0; waitpid(c, &stt, 0);
    n += snprintf(out + n, sizeof out - n, "Forked child: %s\n", WIFEXITED(stt) && WEXITSTATUS(stt) == 0 ? "works (filter and handler inherited)" : "FAILED");

    c = fork();
    if (c == 0) { execl("/system/bin/toybox", "toybox", "true", (char *)NULL); _exit(127); }
    waitpid(c, &stt, 0);
    if (WIFSIGNALED(stt)) n += snprintf(out + n, sizeof out - n, "Exec of another program: killed by signal %d (expected: the new program has no handler; it must be injected, e.g. LD_PRELOAD)\n", WTERMSIG(stt));
    else n += snprintf(out + n, sizeof out - n, "Exec of another program: exit %d (a program without the handler still ran)\n", WEXITSTATUS(stt));
    /* Absolute symlinks inside the guest (Alpine: /bin/sh -> /bin/busybox) must resolve against the guest root, not
     * Android's. openat2 with RESOLVE_IN_ROOT does exactly that in the kernel, if Android lets us call it. */
    {
        char lnk[400]; snprintf(lnk, sizeof lnk, "%s/lnk", p3root);
        unlink(lnk); symlink("/etc/x", lnk);
        long plain = syscall(__NR_newfstatat, AT_FDCWD, "/lnk", &st, 0);
        n += snprintf(out + n, sizeof out - n, "Absolute symlink /lnk -> /etc/x by prefix rewrite: %ld (0 = works; expected to fail, host root is followed)\n", plain);
        int rootfd = open(p3root, O_PATH | O_DIRECTORY);
        struct { unsigned long long flags, mode, resolve; } how = { O_PATH, 0, 0x10 /* RESOLVE_IN_ROOT */ };
        errno = 0;
        long o2 = syscall(437, rootfd, "lnk", &how, sizeof how);
        int e2 = errno;
        if (o2 < 0) n += snprintf(out + n, sizeof out - n, "openat2(RESOLVE_IN_ROOT): FAILED errno %d (%s)\n", e2, e2 == 38 ? "not implemented" : "blocked or unsupported");
        else {
            long sr = syscall(__NR_newfstatat, (int)o2, "", &st, AT_EMPTY_PATH);
            n += snprintf(out + n, sizeof out - n, "openat2(RESOLVE_IN_ROOT) of /lnk: fd ok, fstat of it -> %ld (0 = resolved inside the guest root)\n", sr);
            close((int)o2);
            long t1 = now_ns();
            for (int i = 0; i < N; i++) {
                long f = syscall(437, rootfd, "etc/x", &how, sizeof how);
                syscall(__NR_newfstatat, (int)f, "", &st, AT_EMPTY_PATH); close((int)f);
            }
            long rs = (now_ns() - t1) / N;
            n += snprintf(out + n, sizeof out - n, "stat via openat2+fstat+close (in-root, symlink-safe): %ld ns\n", rs);
        }
        errno = 0;
        long fa = syscall(439, AT_FDCWD, "/etc/x", 0, 0);
        n += snprintf(out + n, sizeof out - n, "faccessat2 (439): %ld errno %d (blocked or missing if -1 with 38/1)\n", fa, errno);
        close(rootfd);
    }
    write(fd, out, n);
    _exit(0);
}

JNIEXPORT jstring JNICALL Java_dev_box_MainActivity_probe3(JNIEnv *e, jobject o, jstring jroot) {
    const char *r = (*e)->GetStringUTFChars(e, jroot, 0);
    snprintf(p3root, sizeof p3root, "%s", r); p3len = strlen(p3root);
    (*e)->ReleaseStringUTFChars(e, jroot, r);
    int pf[2]; char buf[2900] = {0};
    if (pipe(pf)) return (*e)->NewStringUTF(e, "pipe failed");
    pid_t p = fork();
    if (p == 0) { close(pf[0]); p3_child(pf[1]); }
    close(pf[1]);
    int st = 0; waitpid(p, &st, 0);
    ssize_t k = read(pf[0], buf, sizeof buf - 1); if (k < 0) k = 0; buf[k] = 0; close(pf[0]);
    char res[3200];
    if (WIFSIGNALED(st)) snprintf(res, sizeof res, "%sTest process killed by signal %d (Android blocked the trap, or the handler failed)\n", buf, WTERMSIG(st));
    else if (WIFEXITED(st) && WEXITSTATUS(st) >= 90) snprintf(res, sizeof res, "%sFilter install denied by Android (errno %d)\n", buf, WEXITSTATUS(st) - 90);
    else snprintf(res, sizeof res, "%s", buf);
    return (*e)->NewStringUTF(e, res);
}

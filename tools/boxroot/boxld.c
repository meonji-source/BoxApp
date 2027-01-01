/* boxld: runs a program inside the guest root without ptrace (the proot replacement).
 *
 *   BOX_ROOT=<rootfs> BOX_LD=<path of this file> [BOX_BINDS=/dev:/proc:/dev/shm=<host>] [BOX_CWD=/root] boxld <program> [args...]
 *
 * How it works
 *  - A seccomp filter traps the system calls that take paths; a SIGSYS handler in this process rewrites them and redoes
 *    them through a trampoline the filter lets through. About 3 us per call, where proot's tracer costs 100-150 us.
 *  - Absolute paths are resolved by the kernel inside the guest root with openat2(RESOLVE_IN_ROOT), so absolute symlinks
 *    (Alpine's /bin/sh -> /bin/busybox) and ".." behave as in a chroot. Paths under a bind (/proc, /dev, ...) go untouched
 *    or to their host directory.
 *  - A seccomp filter and its handler do not survive execve, so execve is itself translated: the handler runs this program
 *    again with the target as argument, and this program maps the target ELF (and its interpreter) itself and jumps in.
 *    Because the kernel never replaces the process image, the handler stays installed. #! scripts are handled here too.
 *  - Fake root: getuid() and friends say 0, chown is a no-op, files owned by the app show as root.
 * Freestanding: no libc, linked at a fixed high address so it never collides with a guest ET_EXEC program. */
#define HAL_FREESTANDING
#include "../hal/box_hal.h"


typedef unsigned long u64; typedef long i64; typedef unsigned u32; typedef int i32; typedef unsigned short u16; typedef unsigned char u8;

#define AT_FDCWD (-100)
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_REMOVEDIR 0x200
#define AT_EMPTY_PATH 0x1000
#define O_RDONLY 0
#define O_CREAT 0x40
#define O_DIRECTORY 0x4000
#define O_NOFOLLOW 0x8000
#define O_LARGEFILE 0x20000
#define O_CLOEXEC 0x80000
#define O_PATH 0x200000
#define O_TMPFILE_ 0x404000
#define RESOLVE_IN_ROOT 0x10
#define ENOENT 2
#define EBADF 9
#define EXDEV 18
#define ENOTDIR 20
#define EINVAL 22
#define ENOEXEC 8
#define EPERM 1
#define EACCES 13
#define ENAMETOOLONG 36
#define ENOSYS 38
#define ENOSPC 28
#define ENOTTY 25
#define EFAULT 14
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#define MAP_PRIVATE 2
#define MAP_FIXED 0x10
#define MAP_ANONYMOUS 0x20
#define MAP_NORESERVE 0x4000
#define MAP_STACK 0x20000

enum {
    N_getcwd = 17, N_epoll_pwait = 22, N_pselect6 = 72, N_ppoll = 73, N_sigsuspend = 133, N_epoll_pwait2 = 441, N_bind = 200, N_connect = 203, N_fcntl = 25, N_inotify_add_watch = 27, N_mknodat = 33, N_mkdirat = 34, N_unlinkat = 35, N_symlinkat = 36,
    N_linkat = 37, N_renameat = 38, N_statfs = 43, N_truncate = 45, N_faccessat = 48, N_chdir = 49, N_fchdir = 50,
    N_fchmodat = 53, N_fchownat = 54, N_fchown = 55, N_openat = 56, N_close = 57, N_read = 63, N_pread64 = 67, N_readlinkat = 78,
    N_newfstatat = 79, N_fstat = 80, N_utimensat = 88, N_exit = 93, N_exit_group = 94, N_sigaction = 134, N_sigprocmask = 135,
    N_setregid = 143, N_setgid = 144, N_setreuid = 145, N_setuid = 146, N_setresuid = 147, N_getresuid = 148,
    N_setresgid = 149, N_getresgid = 150, N_prctl = 167, N_seccomp = 277, N_getuid = 174, N_getsockopt = 209, N_geteuid = 175, N_getgid = 176, N_getegid = 177, N_gettid = 178,
    N_setgroups = 159, N_munmap = 215, N_execve = 221, N_mmap = 222, N_mprotect = 226, N_renameat2 = 276, N_execveat = 281,
    N_statx = 291, N_openat2 = 437, N_faccessat2 = 439, N_fchmodat2 = 452,
    N_ioctl = 29, N_ftruncate = 46, N_memfd_create = 279, N_setxattr = 5, N_lsetxattr = 6, N_fsetxattr = 7, N_getxattr = 8, N_lgetxattr = 9, N_listxattr = 11, N_llistxattr = 12,
    N_removexattr = 14, N_lremovexattr = 15, N_accept = 202, N_accept4 = 242, N_clone3 = 435
};

/* ---- raw system calls. Every call goes through box_tramp so it is allowed whatever the filter says. ---- */
__asm__(
    ".text\n.balign 16\n.global box_tramp\n.type box_tramp,%function\nbox_tramp:\n"
    "mov x8, x0\nmov x0, x1\nmov x1, x2\nmov x2, x3\nmov x3, x4\nmov x4, x5\nmov x5, x6\nsvc #0\nret\n"
    ".global box_tramp_end\nbox_tramp_end:\n"
    ".global _start\n_start:\nmov x0, sp\nbl boxld_main\nmov x0, #99\nmov x8, #94\nsvc #0\n");
extern long box_tramp(long nr, long a0, long a1, long a2, long a3, long a4, long a5);
extern char box_tramp_end[];
#define sys(n, ...) box_tramp(n, ##__VA_ARGS__)
static long s0(long n) { return box_tramp(n, 0, 0, 0, 0, 0, 0); }
static long s1(long n, long a) { return box_tramp(n, a, 0, 0, 0, 0, 0); }
static long s2(long n, long a, long b) { return box_tramp(n, a, b, 0, 0, 0, 0); }
static long s3(long n, long a, long b, long c) { return box_tramp(n, a, b, c, 0, 0, 0); }
static long s4(long n, long a, long b, long c, long d) { return box_tramp(n, a, b, c, d, 0, 0); }
static long s5(long n, long a, long b, long c, long d, long e) { return box_tramp(n, a, b, c, d, e, 0); }
static long s6(long n, long a, long b, long c, long d, long e, long f) { return box_tramp(n, a, b, c, d, e, f); }

/* ---- tiny libc ---- */
void *memcpy(void *d, const void *s, unsigned long n) { char *a = d; const char *b = s; while (n--) *a++ = *b++; return d; }
void *memmove(void *d, const void *s, unsigned long n) {
    char *a = d; const char *b = s;
    if (a < b) while (n--) *a++ = *b++; else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
void *memset(void *d, int c, unsigned long n) { char *a = d; while (n--) *a++ = (char)c; return d; }
static unsigned long slen(const char *s) { unsigned long n = 0; while (s[n]) n++; return n; }
static int sncmp(const char *a, const char *b, unsigned long n) { for (; n; n--, a++, b++) { if (*a != *b) return (u8)*a - (u8)*b; if (!*a) return 0; } return 0; }
static int seq(const char *a, const char *b) { return sncmp(a, b, 1 << 20) == 0; }
static char *scpy(char *d, const char *s, unsigned long cap) { unsigned long n = slen(s); if (n >= cap) n = cap - 1; memcpy(d, s, n); d[n] = 0; return d; }
static char *utoa(char *p, unsigned long v) { char t[24]; int n = 0; do { t[n++] = '0' + v % 10; v /= 10; } while (v); while (n) *p++ = t[--n]; *p = 0; return p; }
static void die(const char *msg, int code) { s3(64, 2, (long)msg, (long)slen(msg)); s3(64, 2, (long)"\n", 1); s1(N_exit_group, code); for (;;); }

/* ---- state ---- */
static char ROOT[400]; static unsigned long ROOTLEN;
static char ROOTCAN[400]; static unsigned long ROOTCANLEN;
static char LD[400]; static char BINDS[1200];
static char EXE[600];                       /* guest path of the running program, for /proc/self/exe */
static int rootfd = -1;
static int g_glibc;                                              /* the guest is a glibc system: /nb/lib<name>.so is then the glibc build, lib<name>_g.so */
static u32 myuid;
/* Credentials the guest believes it has: root until it drops them (apt's http method does, to _apt, then checks with getresuid/getresgid and that setuid(0) now fails). Shared by fork, kept across exec, as in the kernel. */
static u32 cr_u[3], cr_g[3];
static struct { char g[100]; unsigned gl; char h[400]; unsigned hl; } binds[16];
static int nbinds;
static int trace_all;
static int nogpu;
static char FB[400];                        /* BOX_FB=<host dir>: the stand-in framebuffer /dev/fb0 (a shared file, fbdev ioctls) and the firmware logo under /sys/firmware/acpi/bgrt are on */
static char DRM[400];                       /* BOX_DRM=<host dir>: the stand-in GPU (render node, sysfs overlay, DRM ioctls) is on */
static int trace = -1; static char TRACE[400]; static unsigned long traced;
static char **g_env;                        /* kept so a re-exec without BOX_* in its environment still gets them */

static void parse_binds(void) {
    char *p = BINDS;
    while (*p && nbinds < 16) {
        char *e = p; while (*e && *e != ':') e++;
        char sv = *e; *e = 0;
        char *eq = p; while (*eq && *eq != '=') eq++;
        if (*eq) { *eq = 0; scpy(binds[nbinds].g, p, sizeof binds[0].g); scpy(binds[nbinds].h, eq + 1, sizeof binds[0].h); }
        else { scpy(binds[nbinds].g, p, sizeof binds[0].g); scpy(binds[nbinds].h, p, sizeof binds[0].h); }
        binds[nbinds].gl = slen(binds[nbinds].g); binds[nbinds].hl = slen(binds[nbinds].h);
        nbinds++;
        *e = sv; p = sv ? e + 1 : e;
    }
}

static void open_root(void) {
    long fd = s4(N_openat, AT_FDCWD, (long)ROOT, O_PATH | O_DIRECTORY | O_CLOEXEC, 0);
    if (fd < 0) die("boxld: cannot open BOX_ROOT", 126);
    long hi = s3(N_fcntl, fd, 1030 /* F_DUPFD_CLOEXEC */, 900);
    if (hi >= 0) { s1(N_close, fd); fd = hi; }
    rootfd = (int)fd;
    g_glibc = s3(N_faccessat, rootfd, (long)"usr/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1", 0) == 0
           || s3(N_faccessat, rootfd, (long)"lib/aarch64-linux-gnu/ld-linux-aarch64.so.1", 0) == 0;
}

struct open_how { u64 flags, mode, resolve; };
/* open a path (relative to the guest root, no leading slash) inside the guest root */
static long open_in_root(const char *rel, u64 flags, u64 mode) {
    flags &= ~(u64)O_LARGEFILE;
    if (flags & O_PATH) flags &= O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;   /* open() ignores other flags with O_PATH, openat2() refuses them (musl's realpath passes O_NONBLOCK) */
    struct open_how h = { flags, mode, RESOLVE_IN_ROOT };
    if (!(flags & (O_CREAT | O_TMPFILE_))) h.mode = 0;
    if (!rel[0]) rel = ".";
    long r = s4(N_openat2, rootfd, (long)rel, (long)&h, sizeof h);
    if (r == -EBADF) { open_root(); r = s4(N_openat2, rootfd, (long)rel, (long)&h, sizeof h); }
    return r;
}

static char *procpath(char *buf, long fd);
static int is_self_exe(const char *p);

/* Map a host path (length hl) to its guest spelling. Returns 1 on success, -ENAMETOOLONG if it does not fit, 0 if the
 * path is not in the guest namespace (outside the root and the binds). Longer prefixes win, so a bind inside the root
 * keeps its guest name. */
static int host_to_guest(char *out, unsigned long cap, const char *h, unsigned long hl) {
    const char *gp = 0; unsigned long bl = 0;
    if (ROOTLEN > 1 && hl >= ROOTLEN && sncmp(h, ROOT, ROOTLEN) == 0 && (hl == ROOTLEN || h[ROOTLEN] == '/')) {
        gp = ""; bl = ROOTLEN;
    } else if (ROOTCANLEN > 1 && hl >= ROOTCANLEN && sncmp(h, ROOTCAN, ROOTCANLEN) == 0 && (hl == ROOTCANLEN || h[ROOTCANLEN] == '/')) {
        gp = ""; bl = ROOTCANLEN;
    }
    for (int i = 0; i < nbinds; i++) {
        unsigned long H = binds[i].hl;
        if (H < bl || hl < H || sncmp(h, binds[i].h, H) != 0 || (hl != H && h[H] != '/')) continue;
        gp = binds[i].g; bl = H;
    }
    if (!gp) return 0;
    unsigned long gl = slen(gp), rest = hl - bl;
    if (gl + rest + 1 > cap) return -ENAMETOOLONG;
    memcpy(out, gp, gl); memcpy(out + gl, h + bl, rest); out[gl + rest] = 0;
    if (!out[0]) { if (cap < 2) return -ENAMETOOLONG; out[0] = '/'; out[1] = 0; }
    return 1;
}

/* The absolute guest path of (dfd, relative p). Returns 1 and writes it, 0 when the process is not looking at the guest
 * (a host cwd, or a descriptor outside the root), or -ENAMETOOLONG. A relative ".." is then clamped by the kernel in
 * openat2(RESOLVE_IN_ROOT) exactly as a chroot would, instead of walking into the host above the root. */
static int guest_abs(char *out, unsigned long cap, int dfd, const char *p) {
    char hb[512]; static const char del[] = " (deleted)";
    long n;
    if (dfd == AT_FDCWD) {
        n = s2(N_getcwd, (long)hb, (long)sizeof hb - 1);
        if (n <= 0) return 0;
        n--;                                                            /* getcwd counts the terminating NUL, readlink does not */
        hb[n] = 0;
    } else {
        char pb[40];
        n = s4(N_readlinkat, AT_FDCWD, (long)procpath(pb, dfd), (long)hb, sizeof hb - 1);
        if (n <= 0 || n == (long)sizeof hb - 1) return 0;
        hb[n] = 0;
        if (n > (long)sizeof del - 1 && sncmp(hb + n - (sizeof del - 1), del, sizeof del - 1) == 0) {
            n -= sizeof del - 1; hb[n] = 0;                                 /* an unlinked target is still the same directory */
        }
    }
    int r = host_to_guest(out, cap, hb, (unsigned long)n);
    if (r <= 0) return r;
    unsigned long bl = slen(out), pl = slen(p);
    if (bl == 1) {                                                   /* at the guest root: "/" + p, not "//" + p */
        if (pl + 2 > cap) return -ENAMETOOLONG;
        memcpy(out + 1, p, pl + 1);
        return 1;
    }
    if (bl + 1 + pl + 1 > cap) return -ENAMETOOLONG;
    out[bl] = '/'; memcpy(out + bl + 1, p, pl + 1);
    return 1;
}

/* What a guest path means to the kernel. kind 0: use (dfd,path) as given (host path or relative); kind 1: inside the root.
 * Relative paths are first made absolute in the guest namespace (see guest_abs), so ".." cannot leave the root no matter
 * which descriptor or cwd it is evaluated against. */
struct tp { int kind; int dfd; const char *path; char gbuf[512]; char buf[512]; char nbuf[48]; };
static int drm_overlay(struct tp *t, const char *p);
static int fb_overlay(struct tp *t, const char *p);
/* ---- device modules (HAL) ----
 * A stand-in device (the GPU render node, the framebuffer) is one struct hal_dev: how to recognise its paths and descriptors, open it, make
 * stat() show a character device, and answer its ioctls. The syscall switcher below knows no device by name: it asks every registered module in
 * order. A new device is a new row in hal_register(), not a new `if` in six syscalls. */
struct hal_dev {
    const char *name;
    char *dir;                                        /* host directory from the environment; the module is registered only when set */
    const char *env;                                  /* the variable that carries dir (handed on to every exec) */
    unsigned ty;                                      /* ioctl type byte it owns ('d' for DRM, 'F' for fbdev) */
    int (*overlay)(struct tp *, const char *);        /* classify(): a guest path served from dir (sysfs overlay etc.) */
    int (*is_node)(const char *);                     /* the guest path of the device node */
    long (*open)(u64 flags);
    int (*fd_is)(long fd);
    void (*fix_stat)(long fd, long r, void *st, int byfd);
    void (*fix_statx)(long fd, long r, void *st, int byfd);
    long (*ioctl)(unsigned long req, void *arg);
};
#define HAL_MAXDEV 4
static struct hal_dev hal_dev[HAL_MAXDEV]; static int hal_ndev;
static void classify(struct tp *t, int dfd, const char *p) {
    t->kind = 0; t->dfd = dfd; t->path = p;
    if (!p || !p[0]) return;
    if (EXE[0] && is_self_exe(p)) p = EXE;                           /* /proc/self/exe names the guest program, not this loader */
    if (p[0] != '/') {
        int r = guest_abs(t->gbuf, sizeof t->gbuf, dfd, p);
        if (r < 0) { t->kind = r; return; }
        if (!r) return;
        p = t->gbuf;
    }
    for (int i = 0; i < hal_ndev; i++) if (hal_dev[i].overlay(t, p)) return;
    if (g_glibc && sncmp(p, "/nb/libbox", 10) == 0) {              /* the musl builds cannot load into a glibc program: hand out the _g builds under the same names */
        static const char *const nm[] = { "gbm", "fs", "alsa", "vk" };
        for (int i = 0; i < 4; i++) {
            unsigned long l = slen(nm[i]);
            if (sncmp(p + 10, nm[i], l) == 0 && seq(p + 10 + l, ".so")) {
                char *w = t->nbuf;
                unsigned long k = 10 + l; memcpy(w, p, k); memcpy(w + k, "_g.so", 6);
                p = w; break;
            }
        }
    }
    int best = -1; unsigned bl = 0;
    for (int i = 0; i < nbinds; i++) {
        unsigned gl = binds[i].gl;
        if (sncmp(p, binds[i].g, gl) == 0 && (p[gl] == 0 || p[gl] == '/') && gl >= bl) { best = i; bl = gl; }
    }
    if (best >= 0) {
        if (seq(binds[best].g, binds[best].h)) return;                      /* identity bind */
        unsigned long rl = slen(p + bl);
        if (binds[best].hl + rl + 1 > sizeof t->buf) { t->kind = -ENAMETOOLONG; return; }
        memcpy(t->buf, binds[best].h, binds[best].hl); memcpy(t->buf + binds[best].hl, p + bl, rl + 1);
        t->dfd = AT_FDCWD; t->path = t->buf; return;
    }
    t->kind = 1; t->dfd = rootfd;
    while (*p == '/') p++;
    t->path = p;
}

/* An O_PATH descriptor for the target (follow or not); the caller closes it. */
static long path_fd(int dfd, const char *p, int follow, u64 extra) {
    struct tp t; classify(&t, dfd, p);
    if (t.kind < 0) return t.kind;
    u64 fl = O_PATH | O_CLOEXEC | extra | (follow ? 0 : O_NOFOLLOW);
    if (t.kind == 1) return open_in_root(t.path, fl, 0);
    return s4(N_openat, t.dfd, (long)t.path, (long)fl, 0);
}

/* "/proc/self/fd/N" for an O_PATH descriptor, to feed calls that only take paths (chmod, truncate, xattr, ...). */
static char *procpath(char *buf, long fd) { char *p = buf; memcpy(p, "/proc/self/fd/", 14); p += 14; utoa(p, (unsigned long)fd); return buf; }

/* Parent directory (an O_PATH fd, or AT_FDCWD for host paths) and last component of a path, for calls that do not follow
 * the last component (unlink, mkdir, rename, symlink, mknod). *own says whether *pfd must be closed. */
struct pp { int fd; int own; const char *name; char buf[512]; };
static long parent_of(struct pp *o, int dfd, const char *p) {
    struct tp t; classify(&t, dfd, p);
    if (t.kind < 0) return t.kind;
    if (t.kind == 0) { o->fd = t.dfd; o->own = 0; o->name = t.path; return 0; }
    unsigned long n = slen(t.path);
    if (n >= sizeof o->buf - 2) return -ENAMETOOLONG;
    memcpy(o->buf, t.path, n + 1);
    int trailing = 0;
    while (n > 0 && o->buf[n - 1] == '/') { o->buf[--n] = 0; trailing = 1; }
    if (n == 0) { o->fd = rootfd; o->own = 0; o->name = "."; return 0; }
    unsigned long i = n; while (i > 0 && o->buf[i - 1] != '/') i--;
    const char *name = o->buf + i;
    if (i == 0) { o->fd = rootfd; o->own = 0; }
    else {
        o->buf[i - 1] = 0;
        long fd = open_in_root(o->buf, O_PATH | O_DIRECTORY | O_CLOEXEC, 0);
        if (fd < 0) return fd;
        o->fd = (int)fd; o->own = 1;
    }
    if (trailing) { unsigned long l = slen(name); o->buf[i + l] = '/'; o->buf[i + l + 1] = 0; }
    o->name = name;
    return 0;
}
static void pp_done(struct pp *o) { if (o->own) s1(N_close, o->fd); }

/* ---- fake root ---- */
static int cr_has(const u32 *c, u32 v) { return v == c[0] || v == c[1] || v == c[2]; }
/* setres[ug]id(r, e, s), -1 = keep. Root may set anything; others only values they already hold. */
static long cr_setres(u32 *c, u32 r, u32 e, u32 s) {
    const u32 K = 0xffffffffU;
    if (cr_u[1] != 0) {
        if ((r != K && !cr_has(c, r)) || (e != K && !cr_has(c, e)) || (s != K && !cr_has(c, s))) return -1;
    }
    if (r != K) c[0] = r;
    if (e != K) c[1] = e;
    if (s != K) c[2] = s;
    return 0;
}
static long cr_set1(u32 *c, u32 v) {                              /* setuid/setgid */
    if (cr_u[1] == 0) { c[0] = c[1] = c[2] = v; return 0; }
    if (!cr_has(c, v)) return -1;
    c[1] = v; return 0;
}
static void fix_stat(long r, void *st) { if (r == 0 && st) { u32 *u = (u32 *)((char *)st + 24); if (u[0] == myuid) u[0] = 0; if (u[1] == myuid) u[1] = 0; } }
static void fix_statx(long r, void *st) { if (r == 0 && st) { u32 *u = (u32 *)((char *)st + 20); if (u[0] == myuid) u[0] = 0; if (u[1] == myuid) u[1] = 0; } }

/* A host path inside the guest root (kernel-resolved, so the canonical spelling) shown as the guest sees it. */
static long strip_root(char *b, long r) {
    unsigned long pl = 0;
    if (ROOTLEN > 1 && (unsigned long)r >= ROOTLEN && sncmp(b, ROOT, ROOTLEN) == 0 && ((unsigned long)r == ROOTLEN || b[ROOTLEN] == '/')) pl = ROOTLEN;
    else if (ROOTCANLEN > 1 && (unsigned long)r >= ROOTCANLEN && sncmp(b, ROOTCAN, ROOTCANLEN) == 0 && ((unsigned long)r == ROOTCANLEN || b[ROOTCANLEN] == '/')) pl = ROOTCANLEN;
    if (!pl) return r;
    r -= pl;
    if (r == 0) { b[0] = '/'; return 1; }
    memmove(b, b + pl, r);
    return r;
}
static int is_self_exe(const char *p) {                              /* /proc/self/exe or /proc/<our pid>/exe */
    if (sncmp(p, "/proc/", 6) != 0) return 0;
    const char *q = p + 6;
    if (sncmp(q, "self/exe", 9) == 0) return 1;
    unsigned long pid = (unsigned long)s0(172), v = 0; int d = 0;
    while (*q >= '0' && *q <= '9') { v = v * 10 + (*q - '0'); q++; d++; }
    return d && v == pid && sncmp(q, "/exe", 5) == 0;
}

/* ---- the handler ---- */
/* A seccomp trap is delivered with the signal frame on the calling thread's stack. musl's posix_spawn runs its child on a
 * 5 KB stack, of which the kernel's 4.8 KB frame leaves almost nothing, so the C handler below must not run there: a tiny
 * stub hands it a per-thread stack first. Slots are claimed with a compare-and-swap on the tid, so two threads never share
 * one. If all slots are busy the stub first frees slots left behind by exec'd vfork children, then waits for one rather
 * than falling back to the guest stack: a thread that traps on a 5 KB stack has no room for the handler, and handlers never
 * wait for each other, so waiting cannot deadlock. Only a table that stays stuck (no /proc to tell stale slots apart) ends
 * up on the guest stack. */
#define HSTK_N 64
#define HSTK_SZ 16384
#define ARENA_SZ 16384
#define HSTK_GUARD 16384                                          /* PROT_NONE below each stack (a multiple of any page size up to 16 KB) */
#define HSTK_STRIDE (HSTK_GUARD + HSTK_SZ + ARENA_SZ)            /* per slot: guard | stack | arena (the asm below hard-codes 49152 and 32768) */
char hstk_mem[HSTK_N][HSTK_STRIDE] __attribute__((aligned(16384), used));
u64 hstk_owner[HSTK_N];
char sweep_stk[8192] __attribute__((aligned(16), used));
u32 sweep_lock;
unsigned long g_startstack;
void on_sigsys_impl(int sig, void *info, void *ctx, long slot);
static long do_exec(int dfd, const char *path, char **argv, char **envp, long slot);
static void tlog(long nr, long r, const char *p);
static const char *path_arg(long nr, long *a);
static long h_syscall(long nr, long *a, void *ctx, long slot);
static int stat_startstack(u64 tid, unsigned long *out);
static int cas64(u64 *p, u64 o, u64 n);
long hstk_reclaim(void);
/* Every successful exec of this loader (a vfork/posix_spawn child) leaves its slot set in the parent's shared copy of
 * hstk_owner, because the child's new image replaces the memory before it can clear it. Slots from tasks that have since
 * exec'd or died are freed here: a task that still shares this address space has our mm->start_stack, while an exec'd
 * child has a stack of its own. Runs on sweep_stk, one sweeper at a time, only when every slot is busy. */
__attribute__((noinline, used)) long hstk_reclaim(void) {
    u64 tid = (u64)s0(N_gettid);
    long freed = 0;
    for (int i = 0; i < HSTK_N; i++) {
        u64 o = __atomic_load_n(&hstk_owner[i], __ATOMIC_ACQUIRE);
        if (!o || o == tid) continue;
        unsigned long ss;
        int st = stat_startstack(o, &ss);
        if (st) { if (!g_startstack || ss == g_startstack) continue; }   /* a live thread in this address space */
        else if (s2(130 /* tkill */, (long)o, 0) != -3 /* ESRCH */) continue;   /* cannot tell: do not steal a live slot */
        if (cas64(&hstk_owner[i], o, 0)) freed++;
    }
    return freed;
}
/* File-scope assembly, not a "naked" function: GCC 14 on arm64 ignores the attribute and would wrap this in a prologue. */
void on_sigsys_entry(void);
__asm__(
        ".text\n.balign 4\n.global on_sigsys_entry\n.type on_sigsys_entry, %function\non_sigsys_entry:\n"
        "mov x19, x30\n"                                         /* the kernel's sigreturn trampoline */
        "mov x20, sp\n"                                          /* the signal frame's sp: rt_sigreturn reads the frame there */
        "mov x9, x0\nmov x10, x1\nmov x11, x2\n"
        "mov x22, #0\n"                                          /* whether this trap has swept the table already */
        "mov x23, #1\nlsl x23, x23, #18\n"                       /* how long to wait for a slot before the last resort */
        "0:\n"                                                   /* (re)scan, also after another thread freed a slot */
        "mov x8, #178\nsvc #0\n"                                 /* gettid (allowed from any ip: it is not trapped) */
        "and x13, x0, #63\nmov x14, #64\n"
        "adrp x15, hstk_owner\nadd x15, x15, :lo12:hstk_owner\n"
        "1:\n"
        "add x16, x15, x13, lsl #3\n"
        "ldaxr x17, [x16]\n"
        "cbnz x17, 2f\n"
        "stxr w18, x0, [x16]\n"
        "cbz w18, 3f\n"
        "b 1b\n"
        "2:\n"
        "add x13, x13, #1\nand x13, x13, #63\nsubs x14, x14, #1\nb.ne 1b\n"
        /* every slot is busy: once, free the slots left behind by exec'd vfork children, then rescan */
        "cbnz x22, 8f\n"
        "mov x22, #1\n"
        "adrp x15, sweep_lock\nadd x15, x15, :lo12:sweep_lock\n"
        "mov x16, #1\nldaxr w17, [x15]\ncbnz w17, 5f\nstxr w17, w16, [x15]\ncbnz w17, 5f\n"
        "adrp x15, sweep_stk\nadd x15, x15, :lo12:sweep_stk\nmov x16, #8192\nadd x15, x15, x16\nmov sp, x15\n"
        "sub sp, sp, #32\nstp x9, x10, [sp]\nstr x11, [sp, #16]\n"
        "bl hstk_reclaim\n"
        "ldr x11, [sp, #16]\nldp x9, x10, [sp]\nadd sp, sp, #32\n"
        "adrp x15, sweep_lock\nadd x15, x15, :lo12:sweep_lock\nstlr wzr, [x15]\n"
        "b 0b\n"
        "5:\n"                                                   /* someone else is sweeping: wait for it, then rescan */
        "adrp x15, sweep_lock\nadd x15, x15, :lo12:sweep_lock\n"
        "6:\nldr w17, [x15]\ncbz w17, 0b\n"                         /* a sweeper that was killed holding the lock must not hang every thread: */
        "subs x23, x23, #1\nb.eq 9f\n"                           /* bounded wait, then the last resort below */
        "yield\nb 6b\n"
        "8:\n"                                                   /* all slots genuinely busy: wait for one to be released */
        "yield\n"
        "subs x23, x23, #1\n"
        "b.eq 9f\n"
        "b 0b\n"
        "9:\n"                                                   /* last resort (a stuck table, e.g. no /proc): the guest stack */
        "mov x3, #-1\nmov sp, x20\nb 4f\n"
        "3:\n"
        "adrp x15, hstk_mem\nadd x15, x15, :lo12:hstk_mem\n"
        "mov x16, #49152\nmadd x15, x13, x16, x15\n"             /* slot base = hstk_mem + slot * HSTK_STRIDE */
        "mov x16, #32768\nadd x15, x15, x16\nsub x15, x15, #64\n"   /* top of the stack: past the guard and the stack itself */
        "mov x3, x13\nmov sp, x15\n"
        "4:\n"
        "mov x0, x9\nmov x1, x10\nmov x2, x11\n"
        "bl on_sigsys_impl\n"
        "mov sp, x20\nmov x30, x19\nret\n"
        ".size on_sigsys_entry, .-on_sigsys_entry\n");
void on_sigsys_impl(int sig, void *info, void *ctx, long slot) {
    u64 *regs = (u64 *)((char *)ctx + 184);                          /* arm64 ucontext: uc_mcontext.regs */
    long a[6]; for (int i = 0; i < 6; i++) a[i] = (long)regs[i];
    long nr = (long)regs[8];
    if (trace_all && trace >= 0) { const char *tp = path_arg(nr, a); tlog(nr, 0, tp ? tp : "-"); }   /* BOX_TRACE_ALL: every call, before it runs */
    long r = h_syscall(nr, a, ctx, slot);
    regs[0] = (u64)r;
    if (trace >= 0 && traced < (64UL << 20)) {                        /* debugging aid: failed path calls and every open/exec, to BOX_TRACE */
        const char *p = path_arg(nr, a);
        if (p && r != -14 && ((r < 0 && !(r == -ENOENT && nr != N_openat && nr != N_execve)) || nr == N_execve))
            tlog(nr, r, p);
    }
    if (slot >= 0 && slot < HSTK_N) __atomic_store_n(&hstk_owner[slot], 0, __ATOMIC_RELEASE);
}

static int cas64(u64 *p, u64 o, u64 n) {
    u64 expect = o;
    return __atomic_compare_exchange_n(p, &expect, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

/* mm->start_stack from /proc/<tid>/stat (field 28). Tasks sharing this address space report the same value; an exec
 * replaces the mm and gives a new one, which is how a slot left behind by a vfork child is recognised. */
static int stat_startstack(u64 tid, unsigned long *out) {
    char path[48], buf[1024], d[24];
    int n = 0; const char *pre = "/proc/";
    while (*pre) path[n++] = *pre++;
    if (!tid) { const char *q = "self"; while (*q) path[n++] = *q++; }
    else { int dn = 0; do { d[dn++] = (char)('0' + tid % 10); tid /= 10; } while (tid); while (dn) path[n++] = d[--dn]; }
    const char *suf = "/stat";
    while (*suf) path[n++] = *suf++;
    path[n] = 0;
    long fd = s4(N_openat, AT_FDCWD, (long)path, O_RDONLY, 0);
    if (fd < 0) return 0;
    long r = s3(N_read, fd, (long)buf, sizeof buf - 1);
    s1(N_close, fd);
    if (r <= 0) return 0;
    buf[r] = 0;
    char *e = buf + r;
    while (e > buf && e[-1] != ')') e--;                              /* the comm may contain spaces and ')' */
    if (e == buf) return 0;
    char *p = e;
    while (*p == ' ') p++;
    if (!*p) return 0;
    p++;                                                              /* field 3 is the state letter, not a number */
    unsigned long v = 0;
    for (int field = 4; field <= 28; field++) {
        while (*p == ' ') p++;
        if (*p == '-') p++;
        if (*p < '0' || *p > '9') return 0;
        v = 0;
        while (*p >= '0' && *p <= '9') v = v * 10 + (unsigned long)(*p++ - '0');
    }
    *out = v; return 1;
}


/* ---- stand-in GPU (BOX_DRM) ----
 * Android gives an app no DRM device: Turnip talks to KGSL. Programs that look for a render node anyway (libdrm, Mesa's
 * loader, Chromium's GPU process) then fail with ENOENT or are handed a node they cannot use. With BOX_DRM=<dir> this loader
 * answers for one: /dev/dri/renderD128 opens, and its stat, DRM_IOCTL_VERSION and DRM_IOCTL_GET_CAP give what an msm node
 * gives. The sysfs files libdrm reads (/sys/dev/char/226:128, /sys/class/drm, /sys/devices/platform/box-gpu) are served from
 * <dir>, a real tree made by tools/boxroot/drmtree.sh. It works on syscalls, so it needs no LD_PRELOAD and no libc cooperation:
 * a musl or a glibc program, static or not, sees the same thing.
 * The node's descriptor is a memfd of one magic size. A descriptor is recognised by that (one fstat), which survives exec,
 * dup and fork with no table to keep in step. */
#define DRM_MAJOR 226
#define DRM_MINOR 128
#define DRM_MAGIC 0x42584452UL                                       /* "BXDR" bytes as the size of the memfd */
static const char DRM_NODE[] = "/dev/dri/renderD128";

static int drm_is_node(const char *p) { return p && seq(p, DRM_NODE); }

static long drm_open(u64 flags) {
    long fd = s2(N_memfd_create, (long)"box-drm", (flags & O_CLOEXEC) ? 1 : 0);
    if (fd < 0) return fd;
    long r = s2(N_ftruncate, fd, (long)DRM_MAGIC);
    if (r < 0) { s1(N_close, fd); return r; }
    return fd;
}
static int drm_fd_is_node(long fd) {
    char st[128];
    if (s2(N_fstat, fd, (long)st) != 0) return 0;
    return (*(u32 *)(st + 16) & 0170000) == 0100000 && *(i64 *)(st + 48) == (i64)DRM_MAGIC;
}
/* Everyone sees the real 226:128 through an open fd and through a path alike. libva-drm's vaGetDisplayDRM(fd) gates on
 * drmGetNodeTypeFromFd(fd), which needs maj==226 and S_ISCHR on the fd's stat: with 0:0 through the fd the display came
 * out NULL and Firefox VA-API never initialized (empty boxmedia logcat). With 226:128 everywhere the picture is
 * self-consistent: libdrm's drmGetDevice2(fd) fstats to 226:128 and finds its node in the /dev/dri scan (the path stat
 * of the same node says 226:128 too), KWin advertises 226:128 in its dmabuf feedback and the Qt clients match it, and
 * Zink keeps working: with the single Turnip ICD its choose_pdev fallback takes the first pdev whatever the device
 * number is (zink_screen.c). The old split — 0:0 through fds so Zink's "failed to choose pdev" stayed away — is what
 * broke VA-API; 5ff4414's Qt breakage was the mismatch (KWin said 226:128, the clients' Zink saw 0:0), not 226:128. */
/* Chromium's Zink must find no device number on the descriptor: with 226:128 it fails "failed to choose pdev" unless boxgbm hands it the fake
 * drmGetDevice2 device, and with that fake ANGLE's EGL turns GPU compositing off. With 0:0 through the fd (what it always had before VA-API
 * needed 226:128) it falls back to the one Turnip device and everything is hardware. Set per program in run(); other programs are untouched. */
static int drm_rdev0, drm_path0;
/* Per program, from the HAL table (tools/hal/box_hal.h): which device number the stand-in fd shows (226:128, or 0:0). Called in run() for
 * every exec, so BOX_HAL in that program's environment applies to that program only. Logged once per process into the shared HAL log. */
/* HAL_Q_PRELOAD=none: take libboxgbm.so out of this program's LD_PRELOAD (edited in place: the entry only gets shorter). */
static void hal_unpreload(char **envp) {
    for (char **v = envp; v && *v; v++) {
        char *e = *v;
        if (sncmp(e, "LD_PRELOAD=", 11) != 0) continue;
        char *w = e + 11, *r = w;
        while (*r) {
            while (*r == ' ' || *r == ':') r++;
            char *t = r; while (*t && *t != ' ' && *t != ':') t++;
            int gbm = 0; for (char *q = r; q + 12 <= t; q++) if (sncmp(q, "libboxgbm.so", 12) == 0) gbm = 1;
            if (!gbm && t > r) { if (w != e + 11) *w++ = ' '; for (char *q = r; q < t; q++) *w++ = *q; }
            r = t;
        }
        *w = 0;
        break;
    }
}
static const char *hal_env;                                           /* BOX_HAL of the program being started */
static const char *hal_how, *hal_answer;
static int hal_cons, hal_logged;
static char hal_rdev[24];
static char hal_file[256];
/* BOX_HAL in the program's environment wins; otherwise the guest file /etc/box-hal (one line, same syntax), so a rule can be changed for programs
 * whose environment you do not control (KWin starts with the session) by editing a file and restarting the session. */
static void hal_load(char **envp) {
    hal_env = 0;
    for (char **v = envp; v && *v; v++) if (sncmp(*v, "BOX_HAL=", 8) == 0) hal_env = *v + 8;
    if (hal_env || !ROOTLEN) return;
    char path[440]; scpy(path, ROOT, sizeof path); scpy(path + slen(path), "/etc/box-hal", 16);
    long fd = s3(N_openat, -100, (long)path, 0);
    if (fd < 0) return;
    long n = s3(63, fd, (long)hal_file, sizeof hal_file - 1); s1(57, fd);
    if (n <= 0) return;
    while (n > 0 && (hal_file[n - 1] == '\n' || hal_file[n - 1] == ' ' || hal_file[n - 1] == '\r')) n--;
    hal_file[n] = 0;
    if (n) hal_env = hal_file;
}
static long open_prog(const char *path);
/* The GPU has its DRM identity when the Vulkan layer is installed (see the "auto" note in box_hal.h). */
static int hal_layer(char **envp) {
    for (char **v = envp; v && *v; v++) if (sncmp(*v, "BOX_NO_VKDRM=", 13) == 0) return 0;
    if (!ROOTLEN) return 0;
    char path[440]; scpy(path, ROOT, sizeof path); scpy(path + slen(path), "/usr/share/vulkan/implicit_layer.d/box_drm.json", 60);
    long fd = s3(N_openat, -100, (long)path, 0);
    if (fd < 0) return 0;
    s1(N_close, fd);
    return 1;
}
static char hal_pre[1100]; static char *hal_envbuf[4200];
/* HAL_Q_INJECT: every program gets /nb/libboxgbm.so in LD_PRELOAD (the shim that gives clients the stand-in GPU's buffers), whatever started it. */
static char **hal_inject(char **envp) {
    long f = open_prog("/nb/libboxgbm.so");
    if (f < 0) return envp;
    s1(N_close, f);
    /* the shim links libwayland-client: a glibc guest that has not installed it yet (apt must still run to install it) is left alone */
    if (g_glibc && s3(N_faccessat, rootfd, (long)"usr/lib/aarch64-linux-gnu/libwayland-client.so.0", 0) != 0) return envp;
    int k = 0, have = -1;
    for (char **v = envp; v && *v && k < 4190; v++, k++) { hal_envbuf[k] = *v; if (sncmp(*v, "LD_PRELOAD=", 11) == 0) have = k; }
    if (have >= 0) { for (char *q = hal_envbuf[have] + 11; *q; q++) if (sncmp(q, "libboxgbm.so", 12) == 0) return envp; }
    const char *old = have >= 0 ? hal_envbuf[have] + 11 : "";
    if (slen(old) > 900) return envp;
    memcpy(hal_pre, "LD_PRELOAD=/nb/libboxgbm.so", 27);
    if (*old) { hal_pre[27] = ' '; scpy(hal_pre + 28, old, 900); }
    else hal_pre[27] = 0;
    if (have >= 0) hal_envbuf[have] = hal_pre; else hal_envbuf[k++] = hal_pre;
    hal_envbuf[k] = 0;
    return hal_envbuf;
}
static char **hal_decide(const char *path, char **envp) {
    hal_load(envp);
    hal_cons = hal_consumer_of(path);
    hal_logged = 0;
    hal_answer = hal_ask(hal_cons, HAL_Q_FD_RDEV, hal_env, hal_rdev, sizeof hal_rdev, &hal_how);
    { static char pk[24]; hal_answer = hal_pick(hal_answer, hal_layer(envp), pk, sizeof pk); }
    drm_rdev0 = hal_streq(hal_answer, "0:0");
    { char b[24]; const char *h; drm_path0 = hal_streq(hal_ask(hal_cons, HAL_Q_PATH_RDEV, hal_env, b, sizeof b, &h), "0:0"); }
    char pb[24]; const char *ph;
    if (hal_streq(hal_ask(hal_cons, HAL_Q_PRELOAD, hal_env, pb, sizeof pb, &ph), "none")) hal_unpreload(envp);
    else if (hal_streq(hal_ask(hal_cons, HAL_Q_INJECT, hal_env, pb, sizeof pb, &ph), "on")) envp = hal_inject(envp);
    return envp;
}
static char *hal_pad(char *p, const char *s, unsigned w) { unsigned n = 0; while (*s) { *p++ = *s++; n++; } while (n++ < w) *p++ = ' '; return p; }
static void hal_fd_rdev(void) {                                       /* same line format as hal_log() in box_hal.h */
    if (hal_logged || !ROOTLEN) return;
    hal_logged = 1;
    char line[240], *p = line;
    memcpy(p, "pid ", 4); p += 4; p = utoa(p, (unsigned long)s0(172)); *p++ = ' ';
    p = hal_pad(p, hal_cname[hal_cons], 8); *p++ = ' ';
    p = hal_pad(p, hal_qname[HAL_Q_FD_RDEV], 22); memcpy(p, " -> ", 4); p += 4;
    p = hal_pad(p, hal_answer, 34); *p++ = ' '; *p++ = '[';
    for (const char *t = hal_how; *t; ) *p++ = *t++;
    *p++ = ']'; *p++ = '\n';
    char path[440]; scpy(path, ROOT, sizeof path); scpy(path + slen(path), "/tmp/box-hal.log", 20);
    long fd = s4(N_openat, -100, (long)path, O_CREAT | 0x400 | 1, 0666);
    if (fd < 0) return;
    s3(64, fd, (long)line, (long)(p - line)); s1(57, fd);
}
/* a memfd made to look like the character device */
static void drm_fix_stat(long fd, long r, void *st, int byfd) {
    if (r != 0 || !st || !drm_fd_is_node(fd)) return;
    char *c = (char *)st;
    if (byfd) hal_fd_rdev();
    *(u32 *)(c + 16) = 0020000 | 0666; *(u64 *)(c + 32) = (byfd ? drm_rdev0 : drm_path0) ? 0 : ((u64)DRM_MAJOR << 8) | DRM_MINOR; *(i64 *)(c + 48) = 0;
}
static void drm_fix_statx(long fd, long r, void *st, int byfd) {
    if (r != 0 || !st) return;
    char *c = (char *)st;
    if ((*(u16 *)(c + 28) & 0170000) != 0100000 || *(u64 *)(c + 40) != DRM_MAGIC) return;
    if (byfd) hal_fd_rdev();
    *(u16 *)(c + 28) = 0020000 | 0666; *(u32 *)(c + 128) = (byfd ? drm_rdev0 : drm_path0) ? 0 : DRM_MAJOR; *(u32 *)(c + 132) = (byfd ? drm_rdev0 : drm_path0) ? 0 : DRM_MINOR; *(u64 *)(c + 40) = 0;
}

/* Prefixes served from the tree. A path under one of them goes to <dir>/<rel>. */
static const struct { const char *g; const char *rel; } drm_over[] = {
    { "/sys/dev/char/226:128", "/dev/char/226:128" },
    { "/sys/class/drm", "/class/drm" },
    { "/sys/devices/platform/box-gpu", "/devices/platform/box-gpu" },
    { "/sys/bus/platform", "/bus/platform" },
    { "/dev/dri", "/dri" },                                          /* the directory libdrm lists to find the node; the node itself is answered above, this only has to name it */
};
static int drm_overlay(struct tp *t, const char *p) {
    if (!DRM[0] || p[0] != '/' || (p[1] != 's' && p[1] != 'd')) return 0;
    for (unsigned i = 0; i < sizeof drm_over / sizeof drm_over[0]; i++) {
        unsigned long gl = slen(drm_over[i].g);
        if (sncmp(p, drm_over[i].g, gl) || (p[gl] && p[gl] != '/')) continue;
        unsigned long dl = slen(DRM), rl = slen(drm_over[i].rel), pl = slen(p + gl);
        if (dl + rl + pl + 1 > sizeof t->buf) { t->kind = -ENAMETOOLONG; return 1; }
        memcpy(t->buf, DRM, dl); memcpy(t->buf + dl, drm_over[i].rel, rl); memcpy(t->buf + dl + rl, p + gl, pl + 1);
        t->kind = 0; t->dfd = AT_FDCWD; t->path = t->buf;
        return 1;
    }
    return 0;
}

/* ---- stand-in framebuffer (BOX_FB) ----
 * Plymouth (a distro's own boot splash) draws into /dev/fb0 through its frame-buffer renderer. There is no such device in an app, so with
 * BOX_FB=<dir> this loader answers for it: opening /dev/fb0 opens the real file <dir>/fb0 (pixels, 32 bits each, W*H*4 bytes; W and H are in
 * <dir>/fb0.geom), which the guest maps like a framebuffer and the app maps too, to put the pictures on the screen. stat says character device
 * 29:0, and the fbdev ioctls (type 'F') are answered here. The file is recognised by its device and inode, found once at start.
 * <dir>/bgrt is served as /sys/firmware/acpi/bgrt: the firmware's boot logo, which Plymouth's bgrt theme draws first and puts a spinner under. */
static u64 fb_dev, fb_ino; static u32 fbw, fbh; static char FBFILE[420];
static const char FB_NODE[] = "/dev/fb0";
static int fb_is_node(const char *p) { return p && seq(p, FB_NODE); }

static void fb_init(void) {
    unsigned long dl = slen(FB);
    if (dl + 12 >= sizeof FBFILE) { FB[0] = 0; return; }
    char g[420]; memcpy(g, FB, dl); memcpy(g + dl, "/fb0.geom", 10);
    char buf[40]; long fd = s4(N_openat, AT_FDCWD, (long)g, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) { FB[0] = 0; return; }
    long n = s3(N_read, fd, (long)buf, sizeof buf - 1); s1(N_close, fd);
    if (n <= 0) { FB[0] = 0; return; }
    buf[n] = 0;
    u32 v[2] = {0, 0}; int k = 0;
    for (long i = 0; i < n && k < 2; i++) {
        if (buf[i] >= '0' && buf[i] <= '9') v[k] = v[k] * 10 + (u32)(buf[i] - '0');
        else if (v[k]) k++;
    }
    fbw = v[0]; fbh = v[1];
    memcpy(FBFILE, FB, dl); memcpy(FBFILE + dl, "/fb0", 5);
    char st[128];
    if (!fbw || !fbh || s4(N_newfstatat, AT_FDCWD, (long)FBFILE, (long)st, 0) != 0) { FB[0] = 0; return; }
    fb_dev = *(u64 *)st; fb_ino = *(u64 *)(st + 8);
}
static long fb_open(u64 flags) { return s4(N_openat, AT_FDCWD, (long)FBFILE, (long)(flags & ~(u64)(O_CREAT | 0x200 /* O_TRUNC */ | 0x400 /* O_APPEND */)), 0); }
static int fb_fd_is(long fd) {
    char st[128];
    if (s2(N_fstat, fd, (long)st) != 0) return 0;
    return *(u64 *)st == fb_dev && *(u64 *)(st + 8) == fb_ino;
}
static void fb_fix_stat(long fd, long r, void *st) {
    if (r != 0 || !st || !fb_fd_is(fd)) return;
    char *c = (char *)st;
    *(u32 *)(c + 16) = 0020000 | 0666; *(u64 *)(c + 32) = (29UL << 8); *(i64 *)(c + 48) = 0;
}
static void fb_fix_statx(long r, void *st) {
    if (r != 0 || !st) return;
    char *c = (char *)st;
    if ((*(u16 *)(c + 28) & 0170000) != 0100000 || *(u64 *)(c + 32) != fb_ino || *(u64 *)(c + 40) != (u64)fbw * fbh * 4) return;
    *(u16 *)(c + 28) = 0020000 | 0666; *(u32 *)(c + 128) = 29; *(u32 *)(c + 132) = 0; *(u64 *)(c + 40) = 0;
}
static int fb_overlay(struct tp *t, const char *p) {
    static const char g[] = "/sys/firmware/acpi/bgrt";
    if (!FB[0] || p[0] != '/' || p[1] != 's') return 0;
    unsigned long gl = sizeof g - 1;
    if (sncmp(p, g, gl) || (p[gl] && p[gl] != '/')) return 0;
    unsigned long dl = slen(FB), pl = slen(p + gl);
    if (dl + 5 + pl + 1 > sizeof t->buf) { t->kind = -ENAMETOOLONG; return 1; }
    memcpy(t->buf, FB, dl); memcpy(t->buf + dl, "/bgrt", 5); memcpy(t->buf + dl + 5, p + gl, pl + 1);
    t->kind = 0; t->dfd = AT_FDCWD; t->path = t->buf;
    return 1;
}
/* struct fb_var_screeninfo is 40 u32s, struct fb_fix_screeninfo 80 bytes (LP64). The pixels are R, G, B, A bytes, so the app can copy them straight into an ARGB_8888 bitmap. */
static void fb_var(u32 *v) {
    for (int i = 0; i < 40; i++) v[i] = 0;
    v[0] = fbw; v[1] = fbh; v[2] = fbw; v[3] = fbh;                  /* xres, yres, xres_virtual, yres_virtual (no panning room) */
    v[6] = 32;                                                       /* bits_per_pixel */
    v[8] = 0; v[9] = 8; v[11] = 8; v[12] = 8; v[14] = 16; v[15] = 8; v[17] = 24; v[18] = 8;   /* red at bit 0, green 8, blue 16, alpha 24: the bytes are R, G, B, A in memory, which is what an Android bitmap holds */
    v[22] = 0xffffffffu; v[23] = 0xffffffffu;                        /* height, width in mm: unknown */
}
static long fb_ioctl(unsigned long req, void *arg) {
    switch (req & 0xff) {
    case 0x00: case 0x01: if (!arg) return -EFAULT; fb_var((u32 *)arg); return 0;   /* FBIOGET_VSCREENINFO, FBIOPUT_VSCREENINFO: the mode is fixed, so a request to set one gets the one mode back */
    case 0x02: {                                                     /* FBIOGET_FSCREENINFO */
        if (!arg) return -EFAULT;
        char *c = (char *)arg;
        for (int i = 0; i < 80; i++) c[i] = 0;
        memcpy(c, "BoxFB", 6);
        *(u32 *)(c + 24) = fbw * fbh * 4;                            /* smem_len */
        *(u32 *)(c + 36) = 2;                                        /* visual: FB_VISUAL_TRUECOLOR */
        *(u32 *)(c + 48) = fbw * 4;                                  /* line_length */
        return 0;
    }
    case 0x04: case 0x05: case 0x06: case 0x11: return 0;            /* FBIOGETCMAP, PUTCMAP, PAN_DISPLAY, BLANK: nothing to do */
    }
    return -ENOTTY;
}

/* ---- /dev/tty1 stand-in ----
 * Plymouth's frame-buffer renderer insists on a terminal that opens and looks like a virtual console: ply_terminal_check_for_vt
 * fstats the fd and needs st_rdev to be a tty (major 4) to set vt_number, and the plugin rejects the backend unless the
 * terminal is a VT. An app has no /dev/tty1, so /dev/tty1 (and /dev/tty0..6) open the host's /dev/tty when the app has a
 * controlling terminal, and /dev/null when it doesn't; fstat then says chr 4:1. The VT ioctls (VT_GETSTATE, KDSETMODE, ...)
 * fail on either backing and plymouth traces them and carries on; geometry and palette fall back to 80x24. */
static u64 tty_dev, tty_ino; static char TTYBACK[16]; static int tty_on;
static int tty_is_node(const char *p) {
    if (!p || sncmp(p, "/dev/tty", 8) != 0) return 0;
    return p[8] >= '0' && p[8] <= '6' && (p[9] == 0 || p[9] == '/');
}
static long tty_open(u64 flags) {
    if (!tty_on) {
        long fd = s4(N_openat, AT_FDCWD, (long)"/dev/tty", (long)flags, 0);
        if (fd >= 0) memcpy(TTYBACK, "/dev/tty", 9);
        else { fd = s4(N_openat, AT_FDCWD, (long)"/dev/null", (long)flags, 0); if (fd >= 0) memcpy(TTYBACK, "/dev/null", 11); }
        if (fd < 0) return fd;
        char st[128];
        if (s2(N_fstat, fd, (long)st) != 0) { s1(N_close, fd); return -5; }   /* EIO */
        tty_dev = *(u64 *)st; tty_ino = *(u64 *)(st + 8); tty_on = 1;
        return fd;
    }
    long fd = s4(N_openat, AT_FDCWD, (long)TTYBACK, (long)flags, 0);
    if (fd >= 0) return fd;
    /* e.g. a stat-primed /dev/tty (O_PATH succeeds without a ctty) can't be reopened with ply's
     * O_RDWR|O_NOCTTY|O_NONBLOCK -> ENXIO; fall back to /dev/null and re-identify. */
    fd = s4(N_openat, AT_FDCWD, (long)"/dev/null", (long)flags, 0);
    if (fd < 0) return fd;
    memcpy(TTYBACK, "/dev/null", 11);
    char st[128];
    if (s2(N_fstat, fd, (long)st) != 0) { s1(N_close, fd); return -5; }   /* EIO */
    tty_dev = *(u64 *)st; tty_ino = *(u64 *)(st + 8);
    return fd;
}
static int tty_fd_is(long fd) {
    char st[128];
    if (!tty_on || s2(N_fstat, fd, (long)st) != 0) return 0;
    return *(u64 *)st == tty_dev && *(u64 *)(st + 8) == tty_ino;
}
static void tty_fix_stat(long fd, long r, void *st) {
    if (r != 0 || !st || !tty_fd_is(fd)) return;
    char *c = (char *)st;
    *(u32 *)(c + 16) = 0020000 | 0620; *(u64 *)(c + 32) = (4UL << 8) | 1;   /* st_mode, st_rdev: chr 4:1 */
}
static void tty_fix_statx(long r, void *st) {
    if (r != 0 || !st || !tty_on) return;
    char *c = (char *)st;
    if (*(u64 *)(c + 32) != tty_ino) return;                                /* stx_ino: only the backing itself */
    *(u16 *)(c + 28) = 0020000 | 0620; *(u32 *)(c + 128) = 4; *(u32 *)(c + 132) = 1;
}

struct drm_version { i32 major, minor, patch; u32 pad; u64 name_len; u64 name; u64 date_len; u64 date; u64 desc_len; u64 desc; };
static void drm_str(u64 *len, u64 buf, const char *v) {               /* libdrm asks twice: lengths first, then with buffers */
    u64 n = slen(v), room = *len; *len = n;
    if (buf && room) { if (room < n) n = room; memcpy((void *)buf, v, n); }
}
/* The fake device's shape: 1 CRTC, 1 connected DisplayPort connector, 1 encoder, 1 primary plane, one 1920x1080@60 mode.
 * Structures are the upstream uapi layouts (include/uapi/drm/drm.h and drm_mode.h). */
struct drm_mode_modeinfo { u32 clock; u16 hdisplay, hsync_start, hsync_end, htotal, hskew, vdisplay, vsync_start, vsync_end, vtotal, vscan; u32 vrefresh, flags, type; char name[32]; };
struct drm_mode_card_res { u64 fb_id_ptr, crtc_id_ptr, connector_id_ptr, encoder_id_ptr; u32 count_fbs, count_crtcs, count_connectors, count_encoders, min_width, max_width, min_height, max_height; };
struct drm_mode_crtc { u64 set_connectors_ptr; u32 count_connectors, crtc_id, fb_id, x, y, gamma_size, mode_valid; struct drm_mode_modeinfo mode; };
struct drm_mode_get_encoder { u32 encoder_id, encoder_type, crtc_id, possible_crtcs, possible_clones; };
struct drm_mode_get_connector { u64 encoders_ptr, modes_ptr, props_ptr, prop_values_ptr; u32 count_modes, count_props, count_encoders, encoder_id, connector_id, connector_type, connector_type_id, connection, mm_width, mm_height, subpixel, pad; };
struct drm_mode_get_plane_res { u64 plane_id_ptr; u32 count_planes; };
struct drm_mode_get_plane { u32 plane_id, crtc_id, fb_id, possible_crtcs, gamma_size, count_format_types; u64 format_type_ptr; };
struct drm_mode_get_property { u64 values_ptr, enum_blob_ptr; u32 prop_id, flags; char name[32]; u32 count_values, count_enum_blobs; };
struct drm_mode_obj_get_properties { u64 props_ptr, prop_values_ptr; u32 count_props, obj_id, obj_type; };
struct drm_mode_fb_cmd { u32 fb_id, width, height, handle, pitch; };
struct drm_mode_fb_cmd2 { u32 fb_id, width, height, pixel_format, flags; u32 handles[4], pitches[4], offsets[4]; u64 modifier[4]; };
struct drm_mode_create_dumb { u32 height, width, bpp, flags; u32 handle, pitch; u64 size; };
struct drm_mode_map_dumb { u32 handle, pad; u64 offset; };
struct drm_mode_destroy_dumb { u32 handle; };
struct drm_mode_atomic { u32 flags, count_objs; u64 objs_ptr, count_props_ptr, props_ptr, prop_values_ptr, reserved, user_data; };
struct drm_prime_handle { u32 handle, flags; i32 fd; u32 pad; };
struct drm_gem_flink { u32 handle, name; };
struct drm_gem_open { u32 name, handle; u64 size; };
struct drm_syncobj_create { u32 handle, flags; };
struct drm_syncobj_handle { u32 handle, flags; i32 fd; u32 pad; u64 point; };
struct drm_syncobj_timeline_array { u64 handles, points; u32 count_handles, flags; };
struct drm_syncobj_eventfd { u32 handle, flags; u64 point; i32 fd; u32 pad; };

static const u32 drm_fmts[3] = { 0x34325258u /* XRGB8888 = 'XR24' */, 0x34325241u /* ARGB8888 = 'AR24' */, 0x3231564eu /* NV12 */ };
static void drm_fill_mode(struct drm_mode_modeinfo *m) {
    m->clock = 148500;
    m->hdisplay = 1920; m->hsync_start = 2008; m->hsync_end = 2052; m->htotal = 2200; m->hskew = 0;
    m->vdisplay = 1080; m->vsync_start = 1084; m->vsync_end = 1089; m->vtotal = 1125; m->vscan = 0;
    m->vrefresh = 60000; m->flags = 0; m->type = 0; scpy(m->name, "1920x1080", sizeof m->name);
}
struct drm_bo { u32 handle; long fd; u64 size; u32 pitch; };
static struct drm_bo drm_bo[128]; static unsigned drm_nbo;
static u32 drm_hfind(u32 h) { for (unsigned i = 0; i < drm_nbo; i++) if (drm_bo[i].handle == h) return i + 1; return 0; }
struct drm_fb { u32 id, w, h, fmt; };
static struct drm_fb drm_fb[512]; static unsigned drm_nfb; static u32 drm_fbn = 65;   /* fb ids start at 65, as real drivers do */
static u32 drm_sbn = 1;                                                              /* syncobj handle counter */

static long drm_ioctl(unsigned long req, void *arg) {
    unsigned nr = req & 0xff;
    if (nr == 0x00 && arg) {                                         /* DRM_IOCTL_VERSION: an msm node */
        struct drm_version *v = arg;
        v->major = 1; v->minor = 10; v->patch = 0;
        drm_str(&v->name_len, v->name, "msm"); drm_str(&v->date_len, v->date, "20130625"); drm_str(&v->desc_len, v->desc, "MSM Snapdragon DRM");
        return 0;
    }
    if (nr == 0x0c && arg) {                                         /* DRM_IOCTL_GET_CAP */
        u64 *c = arg; u64 v;
        switch (c[0]) {
        case 0x5: v = 3; break;                                      /* PRIME: import and export */
        case 0x6: v = 1; break;                                      /* TIMESTAMP_MONOTONIC */
        case 0x10: v = 1; break;                                     /* ADDFB2_MODIFIERS */
        case 0x13: v = 1; break;                                     /* SYNCOBJ */
        case 0x14: v = 1; break;                                     /* SYNCOBJ_TIMELINE */
        default: return -EINVAL;
        }
        c[1] = v; return 0;
    }
    if (nr == 0x0d) return 0;                                        /* DRM_IOCTL_SET_CLIENT_CAP */
    if (nr == 0x02 && arg) { static u32 magic; *(u32 *)arg = ++magic + 41; return 0; }   /* DRM_IOCTL_GET_MAGIC: Mesa's Wayland EGL asks for a token to authenticate */
    if (nr == 0x11 || nr == 0x09) return 0;                          /* DRM_IOCTL_AUTH_MAGIC, GEM_CLOSE: accepted */
    if (nr == 0x1e || nr == 0x1f) return -EINVAL;                    /* SET_MASTER/DROP_MASTER: a render node is never master */
    if (nr == 0x0a && arg) { struct drm_gem_flink *g = arg; g->name = g->handle; return 0; }   /* GEM_FLINK: names are handles */
    if (nr == 0x0b && arg) {                                         /* GEM_OPEN */
        struct drm_gem_open *g = arg;
        u32 s = drm_hfind(g->name);
        g->handle = g->name; g->size = s ? drm_bo[s - 1].size : 0;
        return 0;
    }
    if (nr == 0x2d && arg) {                                         /* PRIME_HANDLE_TO_FD: export a BO as an fd */
        struct drm_prime_handle *p = arg;
        u32 s = drm_hfind(p->handle);
        if (!s) return -ENOENT;
        p->fd = (i32)drm_bo[s - 1].fd; p->pad = 0;
        return 0;
    }
    if (nr == 0x2e && arg) {                                         /* PRIME_FD_TO_HANDLE: import an fd as a BO */
        struct drm_prime_handle *p = arg;
        if (p->fd < 0) return -EINVAL;
        char st[128]; u64 sz = 0;
        if (s2(N_fstat, p->fd, (long)st) == 0) sz = *(i64 *)(st + 40);
        unsigned slot = 0; while (slot < sizeof drm_bo / sizeof drm_bo[0] && drm_bo[slot].handle) slot++;
        if (slot >= sizeof drm_bo / sizeof drm_bo[0]) return -ENOSPC;
        drm_bo[slot].handle = slot + 1; drm_bo[slot].fd = (long)p->fd; drm_bo[slot].size = sz; drm_bo[slot].pitch = 0;
        if (slot + 1 > drm_nbo) drm_nbo = slot + 1;
        p->handle = drm_bo[slot].handle; p->pad = 0;
        return 0;
    }
    if (nr == 0xa0 && arg) {                                         /* MODE_GETRESOURCES: 1 CRTC, 1 connector, 1 encoder, no fbs */
        struct drm_mode_card_res *r = arg;
        r->count_fbs = 0; r->count_crtcs = 1; r->count_connectors = 1; r->count_encoders = 1;
        r->min_width = 0; r->max_width = 1920; r->min_height = 0; r->max_height = 1080;
        if (r->crtc_id_ptr) *(u32 *)r->crtc_id_ptr = 1;
        if (r->connector_id_ptr) *(u32 *)r->connector_id_ptr = 1;
        if (r->encoder_id_ptr) *(u32 *)r->encoder_id_ptr = 1;
        return 0;
    }
    if (nr == 0xa1 && arg) {                                         /* MODE_GETCRTC */
        struct drm_mode_crtc *c = arg;
        c->crtc_id = 1; c->fb_id = 0; c->x = 0; c->y = 0; c->gamma_size = 256; c->mode_valid = 1; c->count_connectors = 1;
        drm_fill_mode(&c->mode);
        if (c->set_connectors_ptr) *(u32 *)c->set_connectors_ptr = 1;
        return 0;
    }
    if (nr == 0xa2) return 0;                                        /* MODE_SETCRTC */
    if (nr == 0xa6 && arg) {                                         /* MODE_GETENCODER */
        struct drm_mode_get_encoder *e = arg;
        e->encoder_id = 1; e->encoder_type = 2; e->crtc_id = 1; e->possible_crtcs = 1; e->possible_clones = 0;
        return 0;
    }
    if (nr == 0xa7 && arg) {                                         /* MODE_GETCONNECTOR: a connected DisplayPort with one mode */
        struct drm_mode_get_connector *g = arg;
        g->connector_type = 9; g->connector_type_id = 0; g->connection = 1;
        g->mm_width = 597; g->mm_height = 336; g->subpixel = 0; g->pad = 0;
        g->count_encoders = 1; g->encoder_id = 1; g->connector_id = 1;
        g->count_modes = 1; g->count_props = 1;
        if (g->encoders_ptr) *(u32 *)g->encoders_ptr = 1;
        if (g->modes_ptr) drm_fill_mode((struct drm_mode_modeinfo *)g->modes_ptr);
        if (g->props_ptr) *(u32 *)g->props_ptr = 1;                  /* DPMS */
        if (g->prop_values_ptr) *(u32 *)g->prop_values_ptr = 1;      /* DPMS_ON */
        return 0;
    }
    if (nr == 0xaa && arg) {                                         /* MODE_GETPROPERTY: DPMS */
        struct drm_mode_get_property *p = arg;
        if (p->prop_id != 1) return -EINVAL;
        p->flags = (1 << 3) | (1 << 11);                             /* ENUM | ATOMIC */
        scpy(p->name, "DPMS", sizeof p->name);
        p->count_values = 1; p->count_enum_blobs = 0;
        if (p->values_ptr) *(u32 *)p->values_ptr = 1;
        return 0;
    }
    if (nr == 0xab) return 0;                                        /* MODE_SETPROPERTY */
    if (nr == 0xb9 && arg) {                                         /* MODE_OBJ_GETPROPERTIES: the connector's DPMS */
        struct drm_mode_obj_get_properties *o = arg;
        o->count_props = 1;
        if (o->props_ptr) *(u32 *)o->props_ptr = 1;
        if (o->prop_values_ptr) *(u32 *)o->prop_values_ptr = 1;
        return 0;
    }
    if (nr == 0xba) return 0;                                        /* MODE_OBJ_SETPROPERTY */
    if (nr == 0xb5 && arg) {                                         /* MODE_GETPLANERESOURCES */
        struct drm_mode_get_plane_res *p = arg;
        p->count_planes = 1;
        if (p->plane_id_ptr) *(u32 *)p->plane_id_ptr = 1;
        return 0;
    }
    if (nr == 0xb6 && arg) {                                         /* MODE_GETPLANE: XRGB8888, ARGB8888 and NV12 */
        struct drm_mode_get_plane *p = arg;
        p->plane_id = 1; p->crtc_id = 1; p->fb_id = 0; p->possible_crtcs = 1; p->gamma_size = 256; p->count_format_types = 3;
        if (p->format_type_ptr) { u32 *f = (u32 *)p->format_type_ptr; f[0] = drm_fmts[0]; f[1] = drm_fmts[1]; f[2] = drm_fmts[2]; }
        return 0;
    }
    if (nr == 0xb7) return 0;                                        /* MODE_SETPLANE */
    if (nr == 0xae && arg) {                                         /* MODE_ADDFB */
        struct drm_mode_fb_cmd *f = arg;
        if (drm_nfb >= sizeof drm_fb / sizeof drm_fb[0]) return -ENOSPC;
        struct drm_fb *e = &drm_fb[drm_nfb++];
        e->id = drm_fbn++; e->w = f->width; e->h = f->height; e->fmt = 0;
        f->fb_id = e->id; f->handle = 0; f->pitch = e->w * 4;
        return 0;
    }
    if (nr == 0xb8 && arg) {                                         /* MODE_ADDFB2 */
        struct drm_mode_fb_cmd2 *f = arg;
        if (drm_nfb >= sizeof drm_fb / sizeof drm_fb[0]) return -ENOSPC;
        struct drm_fb *e = &drm_fb[drm_nfb++];
        e->id = drm_fbn++; e->w = f->width; e->h = f->height; e->fmt = f->pixel_format;
        f->fb_id = e->id;
        for (int i = 0; i < 4; i++) f->handles[i] = 0;
        return 0;
    }
    if ((nr == 0xad || nr == 0xce) && arg) {                         /* MODE_GETFB / MODE_GETFB2 */
        u32 id = *(u32 *)arg;
        for (unsigned i = 0; i < drm_nfb; i++) if (drm_fb[i].id == id) {
            if (nr == 0xad) { struct drm_mode_fb_cmd *f = arg; f->width = drm_fb[i].w; f->height = drm_fb[i].h; f->handle = 0; f->pitch = drm_fb[i].w * 4; }
            else { struct drm_mode_fb_cmd2 *f = arg; f->width = drm_fb[i].w; f->height = drm_fb[i].h; f->pixel_format = drm_fb[i].fmt; }
            return 0;
        }
        return -ENOENT;
    }
    if (nr == 0xaf) return 0;                                        /* MODE_RMFB */
    if (nr == 0xb0 || nr == 0xb1) return 0;                          /* MODE_PAGE_FLIP, MODE_DIRTYFB */
    if (nr == 0xbc) return 0;                                        /* MODE_ATOMIC */
    if (nr == 0xb2 && arg) {                                         /* MODE_CREATE_DUMB: a real memfd behind the handle */
        struct drm_mode_create_dumb *d = arg;
        u32 pitch = (d->width * d->bpp + 63) / 64 * 8;
        u64 size = (u64)pitch * d->height;
        long fd = s2(N_memfd_create, (long)"box-dumb", 1);
        if (fd < 0) return fd;
        if (s2(N_ftruncate, fd, (long)size) < 0) { s1(N_close, fd); return -12; }
        unsigned slot = 0; while (slot < sizeof drm_bo / sizeof drm_bo[0] && drm_bo[slot].handle) slot++;
        if (slot >= sizeof drm_bo / sizeof drm_bo[0]) { s1(N_close, fd); return -ENOSPC; }
        drm_bo[slot].handle = slot + 1; drm_bo[slot].fd = fd; drm_bo[slot].size = size; drm_bo[slot].pitch = pitch;
        if (slot + 1 > drm_nbo) drm_nbo = slot + 1;
        d->handle = drm_bo[slot].handle; d->pitch = pitch; d->size = size;
        return 0;
    }
    if (nr == 0xb3 && arg) {                                         /* MODE_MAP_DUMB: offset 0, every BO has its own mmap */
        struct drm_mode_map_dumb *d = arg;
        if (!drm_hfind(d->handle)) return -ENOENT;
        d->offset = 0; d->pad = 0;
        return 0;
    }
    if (nr == 0xb4 && arg) {                                         /* MODE_DESTROY_DUMB */
        struct drm_mode_destroy_dumb *d = arg;
        u32 s = drm_hfind(d->handle);
        if (!s) return -ENOENT;
        s1(N_close, drm_bo[s - 1].fd); drm_bo[s - 1].handle = 0;
        return 0;
    }
    if (nr == 0xbf && arg) { struct drm_syncobj_create *s = arg; s->handle = drm_sbn++; return 0; }   /* SYNCOBJ_CREATE */
    if (nr == 0xc0) return 0;                                        /* SYNCOBJ_DESTROY */
    if (nr == 0xc1 && arg) {                                         /* SYNCOBJ_HANDLE_TO_FD: export as a memfd */
        struct drm_syncobj_handle *s = arg;
        long fd = s2(N_memfd_create, (long)"box-syncobj", 1);
        if (fd < 0) return fd;
        s->fd = (i32)fd; s->pad = 0; s->point = 0;
        return 0;
    }
    if (nr == 0xc2 && arg) { struct drm_syncobj_handle *s = arg; s->handle = drm_sbn++; s->fd = -1; return 0; }   /* SYNCOBJ_FD_TO_HANDLE */
    if (nr == 0xc3 || nr == 0xca) return 0;                          /* SYNCOBJ_WAIT, SYNCOBJ_TIMELINE_WAIT: everything is signalled */
    if (nr == 0xc4 || nr == 0xc5 || nr == 0xcc || nr == 0xcd) return 0; /* SYNCOBJ_RESET, SIGNAL, TRANSFER, TIMELINE_SIGNAL */
    if (nr == 0xcb && arg) {                                         /* SYNCOBJ_QUERY: every timeline point is signalled */
        struct drm_syncobj_timeline_array *q = arg;
        if (q->points) { u64 *p = (u64 *)q->points; for (u32 i = 0; i < q->count_handles; i++) p[i] = 1; }
        return 0;
    }
    if (nr == 0xcf && arg) {                                         /* SYNCOBJ_EVENTFD: signal the eventfd */
        struct drm_syncobj_eventfd *e = arg;
        static const char one = 1;
        if (e->fd >= 0) s3(64 /* write */, e->fd, (long)&one, 1);
        return 0;
    }
    return -ENOTTY;
}

/* fbdev answers in its own shape; these give it the common one. */
static void fbm_fix_stat(long fd, long r, void *st, int byfd) { (void)byfd; fb_fix_stat(fd, r, st); }
static void fbm_fix_statx(long fd, long r, void *st, int byfd) { (void)fd; (void)byfd; fb_fix_statx(r, st); }
static void hal_register(void) {
    hal_ndev = 0;
    if (DRM[0]) hal_dev[hal_ndev++] = (struct hal_dev){ "drm", DRM, "BOX_DRM", 0x64, drm_overlay, drm_is_node, drm_open, drm_fd_is_node, drm_fix_stat, drm_fix_statx, drm_ioctl };
    if (FB[0]) hal_dev[hal_ndev++] = (struct hal_dev){ "fb", FB, "BOX_FB", 0x46, fb_overlay, fb_is_node, fb_open, fb_fd_is, fbm_fix_stat, fbm_fix_statx, fb_ioctl };
}
/* The ioctl filter traps the requests whose type byte (bits 8-15) is one a module owns. With several types the bits where they all agree are
 * compared and the rest ignored: 'd' (0x64) and 'F' (0x46) differ in bits 1 and 5 only, so the mask is 0xdd00 and the value 0x4400, which
 * also traps 'D' and 'f'; those fall through to the real ioctl in the switcher. */
static int hal_ioctl_filter(u32 *mask, u32 *val) {
    if (!hal_ndev) return 0;
    u32 diff = 0; for (int i = 1; i < hal_ndev; i++) diff |= hal_dev[i].ty ^ hal_dev[0].ty;
    u32 m = ~diff & 0xff;
    *mask = m << 8; *val = (hal_dev[0].ty & m) << 8;
    return 1;
}

/* glibc 2.42+ reads and sets terminal attributes with TCGETS2/TCSETS2 (struct termios2); Android's SELinux policy allows only the older
 * TCGETS/TCSETS on a pty and answers EACCES (foot: "failed to get terminal attributes"). termios2 is termios plus two speed words.
 * Returns 1 and sets *res when it handled the request. */
static int termios2_ioctl(long *a, long *res) {
    u32 cmd = (u32)a[1];
    if (cmd == 0x802c542a) {                                         /* TCGETS2 */
        u32 kt[9]; long r = s3(N_ioctl, a[0], 0x5401, (long)kt);
        if (r < 0) { *res = r; return 1; }
        static const u32 hz[16] = { 0, 50, 75, 110, 134, 150, 200, 300, 600, 1200, 1800, 2400, 4800, 9600, 19200, 38400 };
        static const u32 hz2[16] = { 0, 57600, 115200, 230400, 460800, 500000, 576000, 921600, 1000000, 1152000, 1500000, 2000000, 2500000, 3000000, 3500000, 4000000 };
        u32 cf = kt[2], c = cf & 0xf, sp = (cf & 0x1000) ? hz2[c] : hz[c];
        memcpy((void *)a[2], kt, 36);
        ((u32 *)a[2])[9] = sp; ((u32 *)a[2])[10] = sp;               /* c_ispeed, c_ospeed */
        *res = 0; return 1;
    }
    if (cmd == 0x402c542b || cmd == 0x402c542c || cmd == 0x402c542d) {   /* TCSETS2, TCSETSW2, TCSETSF2 */
        u32 kt[9]; memcpy(kt, (void *)a[2], 36);
        *res = s3(N_ioctl, a[0], 0x5402 + (long)(cmd - 0x402c542b), (long)kt); return 1;
    }
    return 0;
}

/* ---- the syscall switcher ---- */
static long h_syscall(long nr, long *a, void *ctx, long slot) {
    struct tp t; char pb[64];
    switch (nr) {
    case N_openat: {
        if (((u64)a[2] & O_TMPFILE_) == O_TMPFILE_) return -95;     /* EOPNOTSUPP, as under proot: Android answers EACCES, which Qt/KDE take as fatal instead of saving through a temp file + rename */
        {   /* Android hides the PCI device list (EACCES). libpci, which Firefox's GPU probe uses, then calls exit(1) and the probe
             * reports nothing, so Firefox blocks every GPU feature. An empty list is what a machine without PCI devices gives. */
            static const char pci[] = "/proc/bus/pci/devices"; const char *q = (const char *)a[1]; int same = q != 0;
            for (unsigned i = 0; same && i < sizeof pci; i++) if (q[i] != pci[i]) same = 0;
            if (same) return s4(N_openat, -100 /* AT_FDCWD */, (long)"/dev/null", a[2] & ~(long)(O_CREAT | 0x200 /* O_TRUNC */), 0);
        }
        for (int i = 0; i < hal_ndev; i++) if (hal_dev[i].is_node((const char *)a[1])) return hal_dev[i].open((u64)a[2]);
        if (tty_is_node((const char *)a[1])) return tty_open((u64)a[2]);
        classify(&t, (int)a[0], (const char *)a[1]);
        if (t.kind < 0) return t.kind;
        if (t.kind == 0) return s4(N_openat, t.dfd, (long)t.path, a[2], a[3]);
        return open_in_root(t.path, (u64)a[2], (u64)a[3]);
    }
    case N_openat2: {
        /* openat2 from the guest: the same translation as openat, but preserving the caller's resolve flags. */
        struct open_how h;
        if (!a[1] || a[2] == 0 || (u64)a[3] < sizeof h) return -EINVAL;
        memcpy(&h, (void *)a[2], sizeof h);
        if ((h.flags & O_TMPFILE_) == O_TMPFILE_) return -95;           /* as openat: Android's EACCES is fatal to Qt/KDE */
        classify(&t, (int)a[0], (const char *)a[1]);
        if (t.kind < 0) return t.kind;
        if (t.kind == 0) {
            h.resolve &= ~(u64)RESOLVE_IN_ROOT;                          /* a host path is already its own root */
            return s4(nr, t.dfd, (long)t.path, (long)&h, sizeof h);
        }
        /* The translated path is resolved from the guest root, so ".." and absolute symlinks stay inside it. RESOLVE_BENEATH
         * is relative to the caller's dirfd and cannot be combined with IN_ROOT, so a caller that asks for it gets ENOSYS below. */
        if (h.resolve & 0x08 /* RESOLVE_BENEATH */) return -ENOSYS;       /* it confines to the caller's dirfd; IN_ROOT would silently widen that, so callers use their own fallback */
        h.resolve |= RESOLVE_IN_ROOT;
        const char *rel = t.path[0] ? t.path : ".";
        long r = s4(N_openat2, rootfd, (long)rel, (long)&h, sizeof h);
        if (r == -EBADF) { open_root(); r = s4(N_openat2, rootfd, (long)rel, (long)&h, sizeof h); }
        return r;
    }
    case N_newfstatat: case N_statx: {
        const char *p = (const char *)a[1];
        int isx = nr == N_statx;
        long flags = isx ? a[2] : a[3];
        if (!p || !p[0]) {                                           /* AT_EMPTY_PATH on a descriptor: no path to translate */
            long r = isx ? s5(nr, a[0], a[1], a[2], a[3], a[4]) : s4(nr, a[0], a[1], a[2], a[3]);
            for (int i = 0; i < hal_ndev; i++) { if (isx) hal_dev[i].fix_statx(a[0], r, (void *)a[4], 1); else hal_dev[i].fix_stat(a[0], r, (void *)a[2], 1); }
            if (isx) fix_statx(r, (void *)a[4]); else fix_stat(r, (void *)a[2]);
            return r;
        }
        for (int i = 0; i < hal_ndev; i++) if (hal_dev[i].is_node(p)) {
            long fd = hal_dev[i].open(O_CLOEXEC)   /* O_RDONLY is 0 */; if (fd < 0) return fd;
            long r = isx ? s5(nr, fd, (long)"", AT_EMPTY_PATH, a[3], a[4]) : s4(nr, fd, (long)"", a[2], AT_EMPTY_PATH);
            if (isx) hal_dev[i].fix_statx(fd, r, (void *)a[4], 0); else hal_dev[i].fix_stat(fd, r, (void *)a[2], 0);
            s1(N_close, fd); return r;
        }
        if (tty_is_node(p)) {
            long fd = tty_open(O_PATH | O_CLOEXEC); if (fd < 0) return fd;
            long r = isx ? s5(nr, fd, (long)"", AT_EMPTY_PATH, a[3], a[4]) : s4(nr, fd, (long)"", a[2], AT_EMPTY_PATH);
            if (isx) tty_fix_statx(r, (void *)a[4]); else tty_fix_stat(fd, r, (void *)a[2]);
            s1(N_close, fd); return r;
        }
        classify(&t, (int)a[0], p);
        if (t.kind < 0) return t.kind;
        long r;
        if (t.kind == 0) r = isx ? s5(nr, t.dfd, (long)t.path, a[2], a[3], a[4]) : s4(nr, t.dfd, (long)t.path, a[2], a[3]);
        else {
            long fd = open_in_root(t.path, O_PATH | O_CLOEXEC | ((flags & AT_SYMLINK_NOFOLLOW) ? O_NOFOLLOW : 0), 0);
            if (fd < 0) return fd;
            if (isx) r = s5(nr, fd, (long)"", flags | AT_EMPTY_PATH, a[3], a[4]);
            else r = s4(nr, fd, (long)"", a[2], flags | AT_EMPTY_PATH);
            s1(N_close, fd);
        }
        if (isx) fix_statx(r, (void *)a[4]); else fix_stat(r, (void *)a[2]);
        return r;
    }
    case N_fstat: { long r = s2(nr, a[0], a[1]); for (int i = 0; i < hal_ndev; i++) hal_dev[i].fix_stat(a[0], r, (void *)a[1], 1); tty_fix_stat(a[0], r, (void *)a[1]); fix_stat(r, (void *)a[1]); return r; }
    case N_ioctl: {
        { long tr; if (termios2_ioctl(a, &tr)) return tr; }                                        /* trapped: DRM requests (type 'd') with BOX_DRM, fbdev ones ('F') with BOX_FB; with both the filter also lets 'D' and 'f' in, which pass through */
        unsigned ty = (unsigned)(a[1] >> 8) & 0xff;
        for (int i = 0; i < hal_ndev; i++) if (ty == hal_dev[i].ty && hal_dev[i].fd_is(a[0])) return hal_dev[i].ioctl((unsigned long)a[1], (void *)a[2]);
        return s3(nr, a[0], a[1], a[2]);
    }
    case N_faccessat: case N_faccessat2: {
        long flags = nr == N_faccessat2 ? a[3] : 0;
        for (int i = 0; i < hal_ndev; i++) if (hal_dev[i].is_node((const char *)a[1])) return (a[2] & 1) ? -EACCES : 0;      /* readable and writable, never executable */
        classify(&t, (int)a[0], (const char *)a[1]);
        if (t.kind < 0) return t.kind;
        if (t.kind == 0) return s4(N_faccessat2, t.dfd, (long)t.path, a[2], flags);
        long fd = open_in_root(t.path, O_PATH | O_CLOEXEC | ((flags & AT_SYMLINK_NOFOLLOW) ? O_NOFOLLOW : 0), 0);
        if (fd < 0) return fd;
        long r = 0;
        if (a[2] != 0) { r = s4(N_faccessat2, fd, (long)"", a[2], flags | AT_EMPTY_PATH); if (r == -ENOSYS) r = 0; }
        s1(N_close, fd);
        return r;
    }
    case N_readlinkat: {
        const char *p = (const char *)a[1];
        if (p && is_self_exe(p)) {
            unsigned long n = slen(EXE); if (n > (unsigned long)a[3]) n = a[3];
            memcpy((void *)a[2], EXE, n); return (long)n;
        }
        classify(&t, (int)a[0], p);
        if (t.kind < 0) return t.kind;
        long r;
        if (t.kind == 0) {
            r = s4(nr, t.dfd, (long)t.path, a[2], a[3]);
            if (r > 0) r = strip_root((char *)a[2], r);
            return r;
        }
        long fd = open_in_root(t.path, O_PATH | O_CLOEXEC | O_NOFOLLOW, 0);
        if (fd < 0) return fd;
        r = s4(nr, fd, (long)"", a[2], a[3]);
        s1(N_close, fd);
        if (r == -ENOENT) r = -EINVAL;                               /* the target exists (we opened it) and is not a link; musl's realpath relies on EINVAL */
        return r;
    }
    case N_getcwd: {
        long r = s2(nr, a[0], a[1]);
        char *b = (char *)a[0];
        if (r > 0) { long n = strip_root(b, r - 1); b[n] = 0; return n + 1; }
        return r;
    }
    case N_chdir: {
        classify(&t, AT_FDCWD, (const char *)a[0]);
        if (t.kind < 0) return t.kind;
        if (t.kind == 0) return s1(N_chdir, (long)t.path);
        long fd = open_in_root(t.path, O_PATH | O_DIRECTORY | O_CLOEXEC, 0);
        if (fd < 0) return fd;
        long r = s1(N_fchdir, fd); s1(N_close, fd);
        return r;
    }
    case N_mkdirat: case N_mknodat: case N_unlinkat: {
        struct pp o; long r = parent_of(&o, (int)a[0], (const char *)a[1]); if (r < 0) return r;
        r = nr == N_mkdirat ? s3(nr, o.fd, (long)o.name, a[2]) : nr == N_mknodat ? s4(nr, o.fd, (long)o.name, a[2], a[3]) : s3(nr, o.fd, (long)o.name, a[2]);
        pp_done(&o); return r;
    }
    case N_symlinkat: {                                              /* the target text is stored as is; only the link's place is translated */
        struct pp o; long r = parent_of(&o, (int)a[1], (const char *)a[2]); if (r < 0) return r;
        r = s3(nr, a[0], o.fd, (long)o.name); pp_done(&o); return r;
    }
    case N_renameat: case N_renameat2: case N_linkat: {
        struct pp o, n; long r = parent_of(&o, (int)a[0], (const char *)a[1]); if (r < 0) return r;
        r = parent_of(&n, (int)a[2], (const char *)a[3]); if (r < 0) { pp_done(&o); return r; }
        if (nr == N_renameat) r = s4(nr, o.fd, (long)o.name, n.fd, (long)n.name);
        else if (nr == N_renameat2) r = s5(nr, o.fd, (long)o.name, n.fd, (long)n.name, a[4]);
        else {
            r = s5(nr, o.fd, (long)o.name, n.fd, (long)n.name, 0);
            if ((r == -EPERM || r == -EACCES || r == -EXDEV) && ((const char *)a[1])[0] == '/')
                r = s3(N_symlinkat, a[1], n.fd, (long)n.name);        /* Android forbids hard links: a symlink to the guest path stands in (what proot --link2symlink does, simplified) */
        }
        pp_done(&o); pp_done(&n); return r;
    }
    case N_fchmodat: case N_fchmodat2: {
        long flags = nr == N_fchmodat2 ? a[3] : 0;
        if ((flags & AT_EMPTY_PATH) && a[1] && !*(const char *)a[1] && (int)a[0] >= 0)   /* fchmodat2(fd, "", AT_EMPTY_PATH): the descriptor itself (systemd-sysusers) */
            return s4(N_fchmodat, AT_FDCWD, (long)procpath(pb, a[0]), a[2], 0);
        if (!(flags & AT_SYMLINK_NOFOLLOW)) {
            long fd = path_fd((int)a[0], (const char *)a[1], 1, 0); if (fd < 0) return fd;
            long r = s4(N_fchmodat, AT_FDCWD, (long)procpath(pb, fd), a[2], 0);
            s1(N_close, fd); return r;
        }
        /* fchmodat2(AT_SYMLINK_NOFOLLOW): operate on the last component without following it. */
        struct pp o; long r = parent_of(&o, (int)a[0], (const char *)a[1]); if (r < 0) return r;
        r = s4(N_fchmodat2, o.fd, (long)o.name, a[2], flags);
        pp_done(&o); return r;
    }
    case N_bind: case N_connect: {                                   /* AF_UNIX path sockets: the path is inside the address */
        const char *ad = (const char *)a[1];
        if (!ad || a[2] < 4 || a[2] > 110 || *(const u16 *)ad != 1 /* AF_UNIX */ || ad[2] == 0) return s3(nr, a[0], a[1], a[2]);
        char path[112]; unsigned long n = a[2] - 2; if (n > 108) n = 108;
        memcpy(path, ad + 2, n); path[n] = 0;
        struct { u16 fam; char p[108]; } sa; memset(&sa, 0, sizeof sa); sa.fam = 1;
        classify(&t, AT_FDCWD, path);
        if (t.kind < 0) return t.kind;
        if (t.kind == 0) {
            unsigned long l = slen(t.path); if (l > 107) return -ENAMETOOLONG;
            memcpy(sa.p, t.path, l + 1);
            return s3(nr, a[0], (long)&sa, 2 + l + 1);
        }
        struct pp o; long r = parent_of(&o, AT_FDCWD, path); if (r < 0) return r;
        char *w = sa.p; memcpy(w, "/proc/self/fd/", 14); w += 14; w = utoa(w, (unsigned long)o.fd); *w++ = '/';
        unsigned long l = slen(o.name); if ((w - sa.p) + l > 107) { pp_done(&o); return -ENAMETOOLONG; }
        memcpy(w, o.name, l + 1); w += l;
        r = s3(nr, a[0], (long)&sa, 2 + (w - sa.p) + 1);
        pp_done(&o); return r;
    }
    case N_sigprocmask: {
        /* Emulated on the saved context: a mask change made inside the handler would be undone by the return from it.
         * A blocked SIGSYS turns the next translated call into a kill, and programs (musl's pthread_create, foot) block everything, so it is never blocked. */
        if (a[3] < 8 || !ctx) return -EINVAL;
        u64 *cur = (u64 *)((char *)ctx + 40);
        if (trace_all && trace >= 0) {                              /* how, requested mask, mask before */
            char b[120]; char *w = b; *w++ = 'm'; *w++ = 'a'; *w++ = 's'; *w++ = 'k'; *w++ = ' ';
            w = utoa(w, (unsigned long)a[0]); *w++ = ' ';
            w = utoa(w, a[1] ? *(const u64 *)a[1] : 0); *w++ = ' '; w = utoa(w, *cur); *w = 0;
            tlog(N_sigprocmask, 0, b);
        }
        u64 old = *cur & ~(1UL << 30);
        if (a[2]) *(u64 *)a[2] = old;
        if (a[1]) {
            u64 m = *(const u64 *)a[1], nw;
            if (a[0] == 0) nw = old | m; else if (a[0] == 1) nw = old & ~m; else if (a[0] == 2) nw = m; else return -EINVAL;
            *cur = nw & ~(1UL << 30);
        }
        return 0;
    }
    case N_sigsuspend: case N_ppoll: case N_epoll_pwait: case N_epoll_pwait2: {
        long ix = nr == N_sigsuspend ? 0 : nr == N_ppoll ? 3 : 4;
        long sz = nr == N_sigsuspend ? a[1] : nr == N_ppoll ? a[4] : a[5];
        u64 m;
        if (a[ix] && sz >= 8) { m = *(const u64 *)a[ix] & ~(1UL << 30); a[ix] = (long)&m; }
        return s6(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
    case N_sigaction:                                                /* programs (foot) reset every handler to default at start: SIGSYS's is ours, leave it */
        if (a[0] == 31) { if (a[2]) memset((void *)a[2], 0, 32); return 0; }
        return s4(nr, a[0], a[1], a[2], a[3]);
    /* Programs that sandbox themselves (Firefox, Chromium) install their own seccomp filter. It would kill our own redone calls
     * (openat2, the trampoline), so it is accepted and dropped: the app believes it is sandboxed, the guest simply is not. */
    case N_prctl:
        if (a[0] == 22 /* PR_SET_SECCOMP */) return 0;
        return s6(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    case N_seccomp:
        if (a[0] == 1 /* SET_MODE_FILTER */ || a[0] == 0 /* SET_MODE_STRICT */) return 0;
        return s6(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    case N_fchownat: case N_fchown: return 0;                        /* fake root: pretend */
    case N_utimensat: {
        const char *p = (const char *)a[1];
        if (!p) return s4(nr, a[0], a[1], a[2], a[3]);
        long fd = path_fd((int)a[0], p, !(a[3] & AT_SYMLINK_NOFOLLOW), 0); if (fd < 0) return fd;
        long r = s4(nr, AT_FDCWD, (long)procpath(pb, fd), a[2], a[3] & ~AT_SYMLINK_NOFOLLOW);
        s1(N_close, fd); return r;
    }
    case N_fsetxattr:                                                /* apk sets a file's capabilities on the descriptor it just wrote */
        if (sncmp((const char *)a[1], "security.", 9) == 0) return 0;
        return s5(nr, a[0], a[1], a[2], a[3], a[4]);
    case N_truncate: case N_statfs: case N_setxattr: case N_lsetxattr: case N_getxattr: case N_lgetxattr:
    case N_listxattr: case N_llistxattr: case N_removexattr: case N_lremovexattr: {
        /* security.* attributes (file capabilities, SELinux labels) cannot be set without privilege; accepting them silently
         * keeps packages like gstreamer (gst-ptp-helper has a capability) from ending apk's run with "1 error". */
        if ((nr == N_setxattr || nr == N_lsetxattr) && sncmp((const char *)a[1], "security.", 9) == 0) return 0;
        long fd = path_fd(AT_FDCWD, (const char *)a[0], 1, 0); if (fd < 0) return fd;
        long r = s5(nr, (long)procpath(pb, fd), a[1], a[2], a[3], a[4]);
        s1(N_close, fd); return r;
    }
    case N_inotify_add_watch: {
        long fd = path_fd(AT_FDCWD, (const char *)a[1], 1, 0); if (fd < 0) return fd;
        long r = s3(nr, a[0], (long)procpath(pb, fd), a[2]);
        s1(N_close, fd); return r;
    }
    case N_execve: return do_exec(AT_FDCWD, (const char *)a[0], (char **)a[1], (char **)a[2], slot);
    case N_execveat: {
        const char *p = (const char *)a[1];
        if ((a[4] & AT_EMPTY_PATH) && p && !p[0] && (int)a[0] >= 0) {
            /* fexecve: the program is the descriptor. Turn it back into a guest path, so the re-exec below can open it. */
            char hb[512], gb[512];
            long n = s4(N_readlinkat, AT_FDCWD, (long)procpath(pb, (int)a[0]), (long)hb, sizeof hb - 1);
            if (n > 0) {
                static const char del[] = " (deleted)";
                if (n > (long)sizeof del - 1 && sncmp(hb + n - (sizeof del - 1), del, sizeof del - 1) == 0) return -ENOENT;
                hb[n] = 0;
                int r = host_to_guest(gb, sizeof gb, hb, (unsigned long)n);
                if (r < 0) return r;
                return do_exec(AT_FDCWD, r > 0 ? gb : hb, (char **)a[2], (char **)a[3], slot);
            }
        }
        return do_exec((int)a[0], p, (char **)a[2], (char **)a[3], slot);
    }
    /* Android's own seccomp filter (installed in every app) has no entry for the plain accept: Android's libc implements accept() with accept4,
     * so the plain call never occurs there. musl calls it directly, so every server in the guest (Xwayland: "SocketUNIXAccept: accept() failed",
     * X11 clients then hung forever, ksmserver among them) got SIGSYS and, from here, ENOSYS. accept4 with no flags is the same call. */
    case N_accept: return s4(N_accept4, a[0], a[1], a[2], 0);
    /* glibc's posix_spawn asks clone3 for CLONE_CLEAR_SIGHAND, which would drop our SIGSYS handler in the child before it runs its first
     * (trapped) call: the child dies with SIGSYS. ENOSYS sends glibc to the plain clone it falls back to, which keeps the handler (pthread_create too). */
    case N_clone3: return -ENOSYS;
    case N_getuid: return cr_u[0];
    case N_geteuid: return cr_u[1];
    case N_getgid: return cr_g[0];
    case N_getegid: return cr_g[1];
    case N_getsockopt: {                                             /* SO_PEERCRED: the peer is root too (plymouthd turns every non-root client away) */
        long r = s5(nr, a[0], a[1], a[2], a[3], a[4]);
        if (r == 0 && a[1] == 1 && a[2] == 17 && a[3] && a[4] && *(u32 *)a[4] >= 12) {
            u32 *c = (u32 *)a[3]; if (c[1] == myuid) { c[1] = 0; c[2] = 0; }
        }
        return r;
    }
    case N_getresuid: for (int i = 0; i < 3; i++) *(u32 *)a[i] = cr_u[i]; return 0;
    case N_getresgid: for (int i = 0; i < 3; i++) *(u32 *)a[i] = cr_g[i]; return 0;
    case N_setuid: return cr_set1(cr_u, (u32)a[0]) ? -EPERM : 0;
    case N_setgid: return cr_set1(cr_g, (u32)a[0]) ? -EPERM : 0;
    case N_setresuid: return cr_setres(cr_u, (u32)a[0], (u32)a[1], (u32)a[2]) ? -EPERM : 0;
    case N_setresgid: return cr_setres(cr_g, (u32)a[0], (u32)a[1], (u32)a[2]) ? -EPERM : 0;
    case N_setreuid: return cr_setres(cr_u, (u32)a[0], (u32)a[1], 0xffffffffU) ? -EPERM : 0;
    case N_setregid: return cr_setres(cr_g, (u32)a[0], (u32)a[1], 0xffffffffU) ? -EPERM : 0;
    case N_setgroups: return cr_u[1] == 0 ? 0 : -EPERM;
    }
    return -ENOSYS;
}

static const char *path_arg(long nr, long *a) {
    switch (nr) {
    case N_openat: case N_openat2: case N_newfstatat: case N_statx: case N_faccessat: case N_faccessat2: case N_readlinkat: case N_mkdirat:
    case N_mknodat: case N_unlinkat: case N_renameat: case N_renameat2: case N_linkat: case N_fchmodat: case N_fchmodat2:
    case N_utimensat: case N_execveat: return (const char *)a[1];
    case N_symlinkat: return (const char *)a[2];
    case N_chdir: case N_truncate: case N_statfs: case N_execve: case N_setxattr: case N_getxattr: case N_listxattr: return (const char *)a[0];
    case N_inotify_add_watch: return (const char *)a[1];
    }
    return 0;
}
static void tlog(long nr, long r, const char *p) {
    char b[640]; char *w = b;
    w = utoa(w, (unsigned long)s0(172)); *w++ = ' ';
    w = utoa(w, (unsigned long)nr); *w++ = ' ';
    if (r < 0) { *w++ = '-'; r = -r; } else *w++ = '+';
    w = utoa(w, (unsigned long)r); *w++ = ' ';
    unsigned long n = slen(p); if (n > 500) n = 500;
    memcpy(w, p, n); w += n; *w++ = '\n';
    s3(64, trace, (long)b, w - b);
    traced += w - b;
}
/* ---- execve: run this program again on the target ---- */
static long do_exec(int dfd, const char *path, char **argv, char **envp, long slot) {
    if (!path) return -EINVAL;
    if (EXE[0] && is_self_exe(path)) path = EXE;                     /* Chromium starts its helper processes (network service, GPU) as /proc/self/exe */
    char pb[64];
    long fd = path_fd(dfd, path, 1, 0);                              /* ENOENT/ENOTDIR here, as the caller expects (shells search PATH) */
    if (fd < 0) return fd;
    long ok = s4(N_faccessat2, fd, (long)"", 1 /* X_OK */, AT_EMPTY_PATH);
    if (ok == -EACCES) { s1(N_close, fd); return ok; }
    {   /* A file that is neither ELF nor #! must fail with ENOEXEC in the caller: shells then run it as a script. The
         * re-exec below cannot report that (the calling image is already gone), so check the magic here. Only regular files
         * can be executed (a directory, fifo or device gives EACCES), and only they can be opened without blocking. */
        char st[128], m[2];
        long sr = s4(N_newfstatat, fd, (long)"", (long)st, AT_EMPTY_PATH);
        if (sr == 0 && (*(u32 *)(st + 16) & 0170000) != 0100000) { s1(N_close, fd); return -EACCES; }
        long rf = s4(N_openat, AT_FDCWD, (long)procpath(pb, fd), O_RDONLY | O_CLOEXEC, 0);
        if (rf < 0) { s1(N_close, fd); return rf; }
        long n = s4(N_pread64, rf, (long)m, 2, 0);
        s1(N_close, rf); s1(N_close, fd);
        if (n < 0) return n;
        if (n < 2 || !((m[0] == 0x7f && m[1] == 'E') || (m[0] == '#' && m[1] == '!'))) return -ENOEXEC;
    }
    long argc = 0, envc = 0; while (argv && argv[argc]) argc++; while (envp && envp[envc]) envc++;
    int have = 0;
    for (long i = 0; i < envc; i++) if (sncmp(envp[i], "BOX_ROOT=", 9) == 0) have = 1;
    long strneed = 0;
    if (!have) {
        strneed = 9 + slen(ROOT) + 1 + 7 + slen(LD) + 1 + 10 + 1;
        if (TRACE[0]) strneed += 10 + slen(TRACE) + 1;
        for (int i = 0; i < hal_ndev; i++) strneed += slen(hal_dev[i].env) + 1 + slen(hal_dev[i].dir) + 1;
        for (int i = 0; i < nbinds; i++) {
            strneed += (i ? 1 : 0) + slen(binds[i].g);
            if (!seq(binds[i].g, binds[i].h)) strneed += 1 + slen(binds[i].h);
        }
    }
    long need = (argc + envc + 16) * 8 + strneed + 64;
    /* Build the new argv/env in the arena beside this thread's handler stack, not in a fresh mapping: a vfork/posix_spawn
     * child shares its parent's address space until exec, so an mmap here would stay mapped in the parent after every
     * spawn. Only an unusually large environment falls back to mmap (and costs one mapping). */
    char *mem; int heap = 0;
    if (slot >= 0 && slot < HSTK_N && need <= ARENA_SZ) mem = hstk_mem[slot] + HSTK_GUARD + HSTK_SZ;
    else {
        mem = (char *)s6(N_mmap, 0, need, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if ((u64)mem > (u64)-4096) return -12;
        heap = 1;
    }
    char **nargv = (char **)mem, **nenv = nargv + argc + 6;
    char *strs = (char *)(nenv + envc + 8);
    nargv[0] = LD; nargv[1] = (char *)"--exec"; nargv[2] = (char *)path;
    for (long i = 0; i < argc; i++) nargv[3 + i] = argv[i];
    nargv[3 + argc] = 0;
    /* BOX_CWD is for the first start only. On a re-exec the cwd is a real host directory inside the root and is inherited;
     * passing BOX_CWD again would reset it to the original directory after every exec (cd /tmp; ./prog would break). */
    long k = 0; for (long i = 0; i < envc; i++) {
        if (sncmp(envp[i], "BOX_CWD=", 8) == 0) continue;
        nenv[k++] = envp[i];
    }
    if (!have) {
        char *p = strs;
        nenv[k++] = p; memcpy(p, "BOX_ROOT=", 9); scpy(p + 9, ROOT, 400); p += 9 + slen(ROOT) + 1;
        nenv[k++] = p; memcpy(p, "BOX_LD=", 7); scpy(p + 7, LD, 400); p += 7 + slen(LD) + 1;
        if (TRACE[0]) { nenv[k++] = p; memcpy(p, "BOX_TRACE=", 10); scpy(p + 10, TRACE, 400); p += 10 + slen(TRACE) + 1; }
        for (int i = 0; i < hal_ndev; i++) { unsigned long el = slen(hal_dev[i].env); nenv[k++] = p; memcpy(p, hal_dev[i].env, el); p[el] = '='; scpy(p + el + 1, hal_dev[i].dir, 400); p += el + 1 + slen(hal_dev[i].dir) + 1; }
        nenv[k++] = p; memcpy(p, "BOX_BINDS=", 10);
        { char *q = p + 10; for (int i = 0; i < nbinds; i++) {
            if (i) *q++ = ':';
            q = scpy(q, binds[i].g, 100) + slen(binds[i].g);
            if (!seq(binds[i].g, binds[i].h)) { *q++ = '='; q = scpy(q, binds[i].h, 400) + slen(binds[i].h); }
        } *q = 0; }
    }
    nenv[k] = 0;
    u64 unblock = 1UL << 30;                                         /* SIGSYS: the handler runs with it blocked, and a blocked seccomp signal kills */
    s4(N_sigprocmask, 1 /* SIG_UNBLOCK */, (long)&unblock, 0, 8);
    long r = s3(N_execve, (long)LD, (long)nargv, (long)nenv);
    if (heap) s2(N_munmap, (long)mem, need);
    return r;
}

/* ---- seccomp filter ---- */
struct sf { u16 code; u8 jt, jf; u32 k; };
struct sfp { u16 len; struct sf *filter; };
static void install(void) {
    unsigned long ss;
    if (stat_startstack(0, &ss)) g_startstack = ss;                  /* identifies stale slots left by exec'd vfork children */
    for (int i = 0; i < HSTK_N; i++) s3(N_mprotect, (long)hstk_mem[i], HSTK_GUARD, 0 /* PROT_NONE */);   /* a guest signal handler that runs deep on a slot stack faults instead of corrupting its neighbour */
    struct { void *h; u64 flags; void *restorer; u64 mask; } sa = { (void *)on_sigsys_entry, 4 /* SA_SIGINFO */, 0, 0 };
    if (s4(N_sigaction, 31, (long)&sa, 0, 8)) die("boxld: sigaction failed", 125);
    s5(N_prctl, 38 /* PR_SET_NO_NEW_PRIVS */, 1, 0, 0, 0);
    static const u32 nrs[] = {
        N_getcwd, N_bind, N_connect, N_sigaction, N_sigprocmask, N_sigsuspend, N_prctl, N_seccomp, N_inotify_add_watch, N_mknodat, N_mkdirat, N_unlinkat, N_symlinkat, N_linkat, N_renameat, N_statfs, N_truncate,
        N_faccessat, N_chdir, N_fchmodat, N_fchownat, N_fchown, N_openat, N_openat2, N_readlinkat, N_newfstatat, N_fstat, N_utimensat,
        N_setregid, N_setgid, N_setreuid, N_setuid, N_setresuid, N_getresuid, N_setresgid, N_getresgid, N_getuid, N_geteuid,
        N_getgid, N_getegid, N_getsockopt, N_setgroups, N_execve, N_renameat2, N_execveat, N_statx, N_faccessat2, N_fchmodat2,
        N_setxattr, N_lsetxattr, N_fsetxattr, N_getxattr, N_lgetxattr, N_listxattr, N_llistxattr, N_removexattr, N_lremovexattr,
        N_clone3 };
    enum { NN = sizeof nrs / sizeof nrs[0] };
    static struct { u32 nr, arg, mask, val; } cond[3] = { { 0x7fff, 0, 0, 0 } };   /* none: ppoll/epoll_pwait are hot in event loops; sigprocmask/sigsuspend must stay trapped so SIGSYS is never blocked (a blocked SIGSYS kills the process) */
    int NC = 1;
    { u32 m, v; if (hal_ioctl_filter(&m, &v)) cond[NC++] = (typeof(cond[0])){ N_ioctl, 1, m, v }; }   /* ioctl: only the types a device module owns (see hal_ioctl_filter) */
    cond[NC++] = (typeof(cond[0])){ N_ioctl, 1, 0xffe0, 0x5420 };   /* ioctl 0x5420-0x543f: TCGETS2 and TCSETS*2 (see termios2_ioctl); the rest of them pass through */
    static struct sf f[200]; int n = 0;
    u64 lo = (u64)(void *)box_tramp, hi = (u64)(void *)box_tramp_end;
    const u16 LD_ = 0x20, JEQ = 0x15, JGE = 0x35, RET = 0x06;
    f[n++] = (struct sf){ LD_, 0, 0, 4 };                            /* arch */
    int i_arch = n; f[n++] = (struct sf){ JEQ, 0, 0, 0xC00000B7 };   /* AUDIT_ARCH_AARCH64 */
    f[n++] = (struct sf){ LD_, 0, 0, 12 };                           /* instruction_pointer, high half */
    int i_hi = n; f[n++] = (struct sf){ JEQ, 0, 0, (u32)(lo >> 32) };
    f[n++] = (struct sf){ LD_, 0, 0, 8 };
    int i_lo = n; f[n++] = (struct sf){ JGE, 0, 0, (u32)lo };
    int i_end = n; f[n++] = (struct sf){ JGE, 0, 0, (u32)hi };
    f[n++] = (struct sf){ RET, 0, 0, 0x7fff0000 };                   /* from the trampoline: allow */
    int l_nr = n; f[n++] = (struct sf){ LD_, 0, 0, 0 };              /* nr */
    int first = n; n += NN;
    int cfirst = n; n += NC;
    f[n++] = (struct sf){ RET, 0, 0, 0x7fff0000 };                   /* nothing matched: allow */
    int bbase = n;
    int l_allow = bbase + 5 * NC, l_trap = l_allow + 1;              /* allow/trap come last so every jump goes forward */
    int blk[3];
    for (int i = 0; i < NC; i++) {                                   /* trap if the 64-bit argument is not zero */
        blk[i] = n;
        if (cond[i].mask) {
            f[n++] = (struct sf){ LD_, 0, 0, 16 + 8 * cond[i].arg };
            f[n++] = (struct sf){ 0x54 /* AND */, 0, 0, cond[i].mask };
            f[n] = (struct sf){ JEQ, (u8)(l_trap - n - 1), 2, cond[i].val }; n++;   /* no match: on to the next block (a second ioctl condition), or allow at the end */
            f[n++] = (struct sf){ RET, 0, 0, 0x7fff0000 };
            f[n++] = (struct sf){ RET, 0, 0, 0x7fff0000 };
            continue;
        }
        f[n++] = (struct sf){ LD_, 0, 0, 16 + 8 * cond[i].arg };
        f[n] = (struct sf){ JEQ, 0, (u8)(l_trap - n - 1), 0 }; n++;
        f[n++] = (struct sf){ LD_, 0, 0, 16 + 8 * cond[i].arg + 4 };
        f[n] = (struct sf){ JEQ, 0, (u8)(l_trap - n - 1), 0 }; n++;
        f[n++] = (struct sf){ RET, 0, 0, 0x7fff0000 };
    }
    f[n++] = (struct sf){ RET, 0, 0, 0x7fff0000 };                   /* l_allow */
    f[n++] = (struct sf){ RET, 0, 0, 0x00030000 };                   /* l_trap: SECCOMP_RET_TRAP */
    f[i_arch].jf = l_allow - i_arch - 1;
    f[i_hi].jf = l_nr - i_hi - 1;
    f[i_lo].jf = l_nr - i_lo - 1;
    f[i_end].jt = l_nr - i_end - 1;
    for (int i = 0; i < NN; i++) f[first + i] = (struct sf){ JEQ, l_trap - (first + i) - 1, 0, nrs[i] };
    for (int i = 0; i < NC; i++) f[cfirst + i] = (struct sf){ JEQ, blk[i] - (cfirst + i) - 1, 0, cond[i].nr };
    struct sfp prog = { (u16)n, f };
    if (s5(N_prctl, 22 /* PR_SET_SECCOMP */, 2 /* FILTER */, (long)&prog, 0, 0)) die("boxld: seccomp filter refused", 124);
}

/* ---- ELF loader ---- */
struct eh { u8 id[16]; u16 type, machine; u32 version; u64 entry, phoff, shoff; u32 flags; u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx; };
struct ph { u32 type, flags; u64 off, vaddr, paddr, filesz, memsz, align; };
struct img { u64 base, entry, phdr; u16 phnum, phent; char interp[256]; int has_interp; };
static u64 PG = 4096;

static long map_elf(int fd, struct img *o) {
    struct eh eh; struct ph ph[40];
    if (s4(N_pread64, fd, (long)&eh, sizeof eh, 0) != sizeof eh) return -ENOEXEC;
    if (eh.id[0] != 0x7f || eh.id[1] != 'E' || eh.id[2] != 'L' || eh.id[3] != 'F' || eh.id[4] != 2 || eh.machine != 183) return -ENOEXEC;
    if (eh.phnum > 40 || eh.phentsize != sizeof(struct ph)) return -ENOEXEC;
    if (s4(N_pread64, fd, (long)ph, eh.phnum * sizeof(struct ph), eh.phoff) != (long)(eh.phnum * sizeof(struct ph))) return -ENOEXEC;
    u64 lo = ~0UL, hi = 0;
    for (int i = 0; i < eh.phnum; i++) if (ph[i].type == 1) {
        u64 s = ph[i].vaddr & ~(PG - 1), e = (ph[i].vaddr + ph[i].memsz + PG - 1) & ~(PG - 1);
        if (s < lo) lo = s;
        if (e > hi) hi = e;
    }
    if (lo > hi) return -ENOEXEC;
    u64 base = 0;
    if (eh.type == 3) {
        long r = s6(N_mmap, 0, hi - lo, 0, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if ((u64)r > (u64)-4096) return r;
        base = (u64)r - lo;
    } else if (eh.type != 2) return -ENOEXEC;
    o->has_interp = 0; o->phdr = 0;
    for (int i = 0; i < eh.phnum; i++) {
        if (ph[i].type == 3 && ph[i].filesz < sizeof o->interp) { s4(N_pread64, fd, (long)o->interp, ph[i].filesz, ph[i].off); o->interp[ph[i].filesz] = 0; o->has_interp = 1; }
        if (ph[i].type != 1) continue;
        u64 va = base + ph[i].vaddr, s = va & ~(PG - 1), off = ph[i].off & ~(PG - 1);
        u64 flen = (va & (PG - 1)) + ph[i].filesz;
        int prot = (ph[i].flags & 4 ? PROT_READ : 0) | (ph[i].flags & 2 ? PROT_WRITE : 0) | (ph[i].flags & 1 ? PROT_EXEC : 0);
        if (flen) {
            long r = s6(N_mmap, s, (flen + PG - 1) & ~(PG - 1), prot, MAP_PRIVATE | MAP_FIXED, fd, off);
            if ((u64)r > (u64)-4096) return r;
        }
        if (ph[i].memsz > ph[i].filesz) {
            u64 fe = va + ph[i].filesz, fpe = (fe + PG - 1) & ~(PG - 1), me = (va + ph[i].memsz + PG - 1) & ~(PG - 1);
            if (fe & (PG - 1)) {                                     /* zero the tail of the last file page */
                if (!(prot & PROT_WRITE)) s3(N_mprotect, s, (flen + PG - 1) & ~(PG - 1), prot | PROT_WRITE);
                memset((void *)fe, 0, fpe - fe);
                if (!(prot & PROT_WRITE)) s3(N_mprotect, s, (flen + PG - 1) & ~(PG - 1), prot);
            }
            if (me > fpe) {
                long r = s6(N_mmap, fpe, me - fpe, prot, MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1, 0);
                if ((u64)r > (u64)-4096) return r;
            }
        }
        if (eh.phoff >= ph[i].off && eh.phoff < ph[i].off + ph[i].filesz) o->phdr = base + ph[i].vaddr + (eh.phoff - ph[i].off);
    }
    o->base = base; o->entry = base + eh.entry; o->phnum = eh.phnum; o->phent = eh.phentsize;
    return 0;
}

/* Opens a guest program for execution. Fills *fd. */
static long open_prog(const char *path) {
    struct tp t; classify(&t, AT_FDCWD, path);
    if (t.kind < 0) return t.kind;
    if (t.kind == 1) return open_in_root(t.path, O_RDONLY | O_CLOEXEC, 0);
    return s4(N_openat, t.dfd, (long)t.path, O_RDONLY | O_CLOEXEC, 0);
}

static void __attribute__((noreturn)) run(const char *path, char **argv, char **envp, u64 *auxv) {
    static char *scr_argv[4200]; char line[300];
    static char *newargv[4200];
    int hops = 0;
    long fd;
    for (;;) {
        envp = hal_decide(path, envp);
        fd = open_prog(path);
        if (fd < 0) die("boxld: cannot open program", 127);
        long n = s4(N_pread64, fd, (long)line, sizeof line - 1, 0);
        if (n > 2 && line[0] == '#' && line[1] == '!') {              /* a script: run its interpreter on it */
            if (++hops > 5) die("boxld: too many #! levels", 126);
            line[n] = 0; char *p = line + 2, *e = p; while (*e && *e != '\n') e++; *e = 0;
            while (*p == ' ' || *p == '\t') p++;
            char *interp = p; while (*p && *p != ' ' && *p != '\t') p++;
            char *arg = 0; if (*p) { *p++ = 0; while (*p == ' ' || *p == '\t') p++; if (*p) arg = p; }
            static char pool[2048]; static unsigned pooln;
            unsigned li = slen(interp) + 1, la = arg ? slen(arg) + 1 : 0;
            if (pooln + li + la > sizeof pool) pooln = 0;            /* five levels of #! never need more */
            char *pi = pool + pooln; memcpy(pi, interp, li); pooln += li;
            char *pa = 0; if (arg) { pa = pool + pooln; memcpy(pa, arg, la); pooln += la; }
            int k = 0; scr_argv[k++] = pi; if (pa) scr_argv[k++] = pa; scr_argv[k++] = (char *)path;
            int m = 1; while (argv[m] && k < 4190) scr_argv[k++] = argv[m++];
            scr_argv[k] = 0;
            for (int i = 0; i <= k; i++) newargv[i] = scr_argv[i];
            argv = newargv; path = newargv[0];
            s1(N_close, fd);
            continue;
        }
        break;
    }
    scpy(EXE, path, sizeof EXE);
    if (EXE[0] != '/') {                                             /* /proc/self/exe must be absolute, even when the program was started by a relative path */
        char gb[600]; int r = guest_abs(gb, sizeof gb, AT_FDCWD, EXE);
        if (r > 0) scpy(EXE, gb, sizeof EXE);
    }
    struct img prog, interp;
    long r = map_elf((int)fd, &prog);
    s1(N_close, fd);
    if (r < 0) die(r == -ENOEXEC ? "boxld: exec format error" : "boxld: cannot map program", 126);
    u64 entry = prog.entry, ibase = 0;
    if (prog.has_interp) {
        long ifd = open_prog(prog.interp);
        if (ifd < 0) die("boxld: cannot open the program's interpreter", 127);
        r = map_elf((int)ifd, &interp); s1(N_close, ifd);
        if (r < 0) die("boxld: cannot map the interpreter", 126);
        entry = interp.entry; ibase = interp.base;
    }
    /* the new stack */
    unsigned long ssz = 8UL << 20;
    char *stk = (char *)s6(N_mmap, 0, ssz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
    if ((u64)stk > (u64)-4096) die("boxld: no memory for the stack", 126);
    int argc = 0, envc = 0, na = 0; while (argv[argc]) argc++; while (envp[envc]) envc++; while (auxv[na * 2]) na++;
    u64 *sp = (u64 *)(stk + ssz - 4096);
    sp -= 1 + argc + 1 + envc + 1 + (na + 8) * 2;
    sp = (u64 *)((u64)sp & ~15UL);
    u64 *w = sp; *w++ = argc;
    for (int i = 0; i < argc; i++) *w++ = (u64)argv[i];
    *w++ = 0;
    for (int i = 0; i < envc; i++) *w++ = (u64)envp[i];
    *w++ = 0;
    for (int i = 0; i < na; i++) {
        u64 t = auxv[i * 2];
        if (t == 3 || t == 4 || t == 5 || t == 7 || t == 9 || t == 31) continue;
        *w++ = t; *w++ = auxv[i * 2 + 1];
    }
    *w++ = 3; *w++ = prog.phdr; *w++ = 4; *w++ = prog.phent; *w++ = 5; *w++ = prog.phnum;
    *w++ = 7; *w++ = ibase; *w++ = 9; *w++ = prog.entry; *w++ = 31; *w++ = (u64)path;
    *w++ = 0; *w++ = 0;
    {   /* process name as ps shows it: the program's, not boxld's */
        const char *b = path, *q = b; for (; *q; q++) if (*q == '/') b = q + 1;
        char nm[16]; scpy(nm, b, 16); s5(N_prctl, 15 /* PR_SET_NAME */, (long)nm, 0, 0, 0);
    }
    __asm__ volatile("mov x9, %0\nmov x10, %1\nmov sp, x9\nmov x0, xzr\nmov x1, xzr\nmov x2, xzr\nmov x3, xzr\nmov x4, xzr\nmov x5, xzr\nmov x6, xzr\nmov x7, xzr\n"
                     "mov x8, xzr\nmov x29, xzr\nmov x30, xzr\nbr x10\n" :: "r"(sp), "r"(entry) : "x9", "x10", "memory");
    for (;;);
}

void boxld_main(u64 *sp) {
    long argc = (long)sp[0]; char **argv = (char **)(sp + 1); char **envp = argv + argc + 1;
    char **e = envp; while (*e) e++;
    u64 *auxv = (u64 *)(e + 1);
    g_env = envp;
    for (u64 *a = auxv; a[0]; a += 2) if (a[0] == 6) PG = a[1];
    const char *cwd = 0;
    for (char **v = envp; *v; v++) {
        if (sncmp(*v, "BOX_ROOT=", 9) == 0) scpy(ROOT, *v + 9, sizeof ROOT);
        else if (sncmp(*v, "BOX_LD=", 7) == 0) scpy(LD, *v + 7, sizeof LD);
        else if (sncmp(*v, "BOX_BINDS=", 10) == 0) scpy(BINDS, *v + 10, sizeof BINDS);
        else if (sncmp(*v, "BOX_CWD=", 8) == 0) cwd = *v + 8;
        else if (sncmp(*v, "BOX_TRACE=", 10) == 0) scpy(TRACE, *v + 10, sizeof TRACE);
        else if (sncmp(*v, "BOX_TRACE_ALL=", 14) == 0) trace_all = 1;
        else if (sncmp(*v, "BOX_DRM=", 8) == 0) scpy(DRM, *v + 8, sizeof DRM);
        else if (sncmp(*v, "BOX_FB=", 7) == 0) scpy(FB, *v + 7, sizeof FB);
        else if (sncmp(*v, "BOX_NO_GPU=", 11) == 0) nogpu = 1;
    }
    if (nogpu) DRM[0] = 0;
    if (FB[0]) fb_init();
    hal_register();
    if (argc < 2 || !ROOT[0] || !LD[0]) die("usage: BOX_ROOT=<rootfs> BOX_LD=<this file> boxld <program> [args...]", 2);
    ROOTLEN = slen(ROOT);
    while (ROOTLEN > 1 && ROOT[ROOTLEN - 1] == '/') ROOT[--ROOTLEN] = 0;
    myuid = (u32)s0(N_getuid);
    parse_binds();
    open_root();
    { char pb[40]; procpath(pb, rootfd); long n = s4(N_readlinkat, AT_FDCWD, (long)pb, (long)ROOTCAN, sizeof ROOTCAN - 1);
      if (n > 0) { ROOTCAN[n] = 0; ROOTCANLEN = n; } }
    if (TRACE[0]) {
        long tf = s4(N_openat, AT_FDCWD, (long)TRACE, 1 | 0x40 | 0x400 | O_CLOEXEC, 0644);   /* O_WRONLY|O_CREAT|O_APPEND */
        if (tf >= 0) { long hi = s3(N_fcntl, tf, 1030, 901); if (hi >= 0) { s1(N_close, tf); tf = hi; } trace = (int)tf; }
    }
    install();
    if (cwd) { long a0[6] = { (long)cwd }; h_syscall(N_chdir, a0, 0, -1); }
    if (seq(argv[1], "--exec")) { if (argc < 4) die("boxld: bad --exec", 2); run(argv[2], argv + 3, envp, auxv); }
    run(argv[1], argv + 1, envp, auxv);
}

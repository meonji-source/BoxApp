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
    N_fchmodat = 53, N_fchownat = 54, N_fchown = 55, N_openat = 56, N_close = 57, N_pread64 = 67, N_readlinkat = 78,
    N_newfstatat = 79, N_fstat = 80, N_utimensat = 88, N_exit = 93, N_exit_group = 94, N_sigaction = 134, N_sigprocmask = 135,
    N_setregid = 143, N_setgid = 144, N_setreuid = 145, N_setuid = 146, N_setresuid = 147, N_getresuid = 148,
    N_setresgid = 149, N_getresgid = 150, N_prctl = 167, N_seccomp = 277, N_getuid = 174, N_geteuid = 175, N_getgid = 176, N_getegid = 177,
    N_setgroups = 159, N_munmap = 215, N_execve = 221, N_mmap = 222, N_mprotect = 226, N_renameat2 = 276, N_execveat = 281,
    N_statx = 291, N_openat2 = 437, N_faccessat2 = 439, N_fchmodat2 = 452,
    N_setxattr = 5, N_lsetxattr = 6, N_getxattr = 8, N_lgetxattr = 9, N_listxattr = 11, N_llistxattr = 12,
    N_removexattr = 14, N_lremovexattr = 15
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
static u32 myuid;
static struct { char g[100]; unsigned gl; char h[400]; unsigned hl; } binds[16];
static int nbinds;
static int trace_all;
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

/* What a guest path means to the kernel. kind 0: use (dfd,path) as given (host path or relative); kind 1: inside the root. */
struct tp { int kind; int dfd; const char *path; char buf[512]; };
static void classify(struct tp *t, int dfd, const char *p) {
    t->kind = 0; t->dfd = dfd; t->path = p;
    if (!p || p[0] != '/') return;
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
struct pp { int fd; int own; const char *name; char buf[4096]; };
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
static long do_exec(int dfd, const char *path, char **argv, char **envp);
static void tlog(long nr, long r, const char *p);

static long h_syscall(long nr, long *a, void *ctx) {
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
        classify(&t, (int)a[0], (const char *)a[1]);
        if (t.kind < 0) return t.kind;
        if (t.kind == 0) return s4(N_openat, t.dfd, (long)t.path, a[2], a[3]);
        return open_in_root(t.path, (u64)a[2], (u64)a[3]);
    }
    case N_newfstatat: case N_statx: {
        const char *p = (const char *)a[1];
        int isx = nr == N_statx;
        long flags = isx ? a[2] : a[3];
        if (!p || !p[0]) {                                           /* AT_EMPTY_PATH on a descriptor: no path to translate */
            long r = isx ? s5(nr, a[0], a[1], a[2], a[3], a[4]) : s4(nr, a[0], a[1], a[2], a[3]);
            if (isx) fix_statx(r, (void *)a[4]); else fix_stat(r, (void *)a[2]);
            return r;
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
    case N_fstat: { long r = s2(nr, a[0], a[1]); fix_stat(r, (void *)a[1]); return r; }
    case N_faccessat: case N_faccessat2: {
        long flags = nr == N_faccessat2 ? a[3] : 0;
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
        long fd = path_fd((int)a[0], (const char *)a[1], 1, 0); if (fd < 0) return fd;
        long r = s4(N_fchmodat, AT_FDCWD, (long)procpath(pb, fd), a[2], 0);
        s1(N_close, fd); return r;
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
    case N_truncate: case N_statfs: case N_setxattr: case N_lsetxattr: case N_getxattr: case N_lgetxattr:
    case N_listxattr: case N_llistxattr: case N_removexattr: case N_lremovexattr: {
        long fd = path_fd(AT_FDCWD, (const char *)a[0], 1, 0); if (fd < 0) return fd;
        long r = s5(nr, (long)procpath(pb, fd), a[1], a[2], a[3], a[4]);
        s1(N_close, fd); return r;
    }
    case N_inotify_add_watch: {
        long fd = path_fd(AT_FDCWD, (const char *)a[1], 1, 0); if (fd < 0) return fd;
        long r = s3(nr, a[0], (long)procpath(pb, fd), a[2]);
        s1(N_close, fd); return r;
    }
    case N_execve: return do_exec(AT_FDCWD, (const char *)a[0], (char **)a[1], (char **)a[2]);
    case N_execveat: return do_exec((int)a[0], (const char *)a[1], (char **)a[2], (char **)a[3]);
    case N_getuid: case N_geteuid: case N_getgid: case N_getegid: return 0;
    case N_getresuid: case N_getresgid: for (int i = 0; i < 3; i++) *(u32 *)a[i] = 0; return 0;
    case N_setuid: case N_setgid: case N_setreuid: case N_setregid: case N_setresuid: case N_setresgid: case N_setgroups: return 0;
    }
    return -ENOSYS;
}

static const char *path_arg(long nr, long *a) {
    switch (nr) {
    case N_openat: case N_newfstatat: case N_statx: case N_faccessat: case N_faccessat2: case N_readlinkat: case N_mkdirat:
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
static void on_sigsys(int sig, void *info, void *ctx) {
    u64 *regs = (u64 *)((char *)ctx + 184);                          /* arm64 ucontext: uc_mcontext.regs */
    long a[6]; for (int i = 0; i < 6; i++) a[i] = (long)regs[i];
    long nr = (long)regs[8];
    if (trace_all && trace >= 0) { const char *tp = path_arg(nr, a); tlog(nr, 0, tp ? tp : "-"); }   /* BOX_TRACE_ALL: every call, before it runs */
    long r = h_syscall(nr, a, ctx);
    regs[0] = (u64)r;
    if (trace >= 0 && traced < (64UL << 20)) {                        /* debugging aid: failed path calls and every open/exec, to BOX_TRACE */
        const char *p = path_arg(nr, a);
        if (p && r != -14 && ((r < 0 && !(r == -ENOENT && nr != N_openat && nr != N_execve)) || nr == N_execve))
            tlog(nr, r, p);
    }
}

/* ---- execve: run this program again on the target ---- */
static long do_exec(int dfd, const char *path, char **argv, char **envp) {
    if (!path) return -EINVAL;
    if (EXE[0] && is_self_exe(path)) path = EXE;                     /* Chromium starts its helper processes (network service, GPU) as /proc/self/exe */
    long fd = path_fd(dfd, path, 1, 0);                              /* ENOENT/ENOTDIR here, as the caller expects (shells search PATH) */
    if (fd < 0) return fd;
    long ok = s4(N_faccessat2, fd, (long)"", 1 /* X_OK */, AT_EMPTY_PATH);
    s1(N_close, fd);
    if (ok == -EACCES) return ok;
    long argc = 0, envc = 0; while (argv && argv[argc]) argc++; while (envp && envp[envc]) envc++;
    int have = 0;
    for (long i = 0; i < envc; i++) if (sncmp(envp[i], "BOX_ROOT=", 9) == 0) have = 1;
    char *mem = (char *)s6(N_mmap, 0, (argc + envc + 16) * 8 + 16384, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if ((u64)mem > (u64)-4096) return -12;
    char **nargv = (char **)mem, **nenv = nargv + argc + 6;
    char *strs = (char *)(nenv + envc + 8);
    nargv[0] = LD; nargv[1] = (char *)"--exec"; nargv[2] = (char *)path;
    for (long i = 0; i < argc; i++) nargv[3 + i] = argv[i];
    nargv[3 + argc] = 0;
    long k = 0; for (long i = 0; i < envc; i++) nenv[k++] = envp[i];
    if (!have) {
        char *p = strs;
        nenv[k++] = p; memcpy(p, "BOX_ROOT=", 9); scpy(p + 9, ROOT, 400); p += 9 + slen(ROOT) + 1;
        nenv[k++] = p; memcpy(p, "BOX_LD=", 7); scpy(p + 7, LD, 400); p += 7 + slen(LD) + 1;
        if (TRACE[0]) { nenv[k++] = p; memcpy(p, "BOX_TRACE=", 10); scpy(p + 10, TRACE, 400); p += 10 + slen(TRACE) + 1; }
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
    s2(N_munmap, (long)mem, (argc + envc + 16) * 8 + 16384);
    return r;
}

/* ---- seccomp filter ---- */
struct sf { u16 code; u8 jt, jf; u32 k; };
struct sfp { u16 len; struct sf *filter; };
static void install(void) {
    struct { void *h; u64 flags; void *restorer; u64 mask; } sa = { (void *)on_sigsys, 4 /* SA_SIGINFO */, 0, 0 };
    if (s4(N_sigaction, 31, (long)&sa, 0, 8)) die("boxld: sigaction failed", 125);
    s5(N_prctl, 38 /* PR_SET_NO_NEW_PRIVS */, 1, 0, 0, 0);
    static const u32 nrs[] = {
        N_getcwd, N_bind, N_connect, N_sigaction, N_sigprocmask, N_sigsuspend, N_prctl, N_seccomp, N_inotify_add_watch, N_mknodat, N_mkdirat, N_unlinkat, N_symlinkat, N_linkat, N_renameat, N_statfs, N_truncate,
        N_faccessat, N_chdir, N_fchmodat, N_fchownat, N_fchown, N_openat, N_readlinkat, N_newfstatat, N_fstat, N_utimensat,
        N_setregid, N_setgid, N_setreuid, N_setuid, N_setresuid, N_getresuid, N_setresgid, N_getresgid, N_getuid, N_geteuid,
        N_getgid, N_getegid, N_setgroups, N_execve, N_renameat2, N_execveat, N_statx, N_faccessat2, N_fchmodat2,
        N_setxattr, N_lsetxattr, N_getxattr, N_lgetxattr, N_listxattr, N_llistxattr, N_removexattr, N_lremovexattr };
    enum { NN = sizeof nrs / sizeof nrs[0] };
    static const struct { u32 nr, arg; } cond[] = { { 0x7fff, 0 } };   /* none: ppoll/epoll_pwait are hot in event loops; sigprocmask/sigsuspend must stay trapped so SIGSYS is never blocked (a blocked SIGSYS kills the process) */
    enum { NC = sizeof cond / sizeof cond[0] };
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
    int blk[NC];
    for (int i = 0; i < NC; i++) {                                   /* trap if the 64-bit argument is not zero */
        blk[i] = n;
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
    }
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
    if (cwd) { long a0[6] = { (long)cwd }; h_syscall(N_chdir, a0, 0); }
    if (seq(argv[1], "--exec")) { if (argc < 4) die("boxld: bad --exec", 2); run(argv[2], argv + 3, envp, auxv); }
    run(argv[1], argv + 1, envp, auxv);
}

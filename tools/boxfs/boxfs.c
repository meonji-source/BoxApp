// libboxfs.so: LD_PRELOAD shim for the nested desktop. Under proot every stat/access/readlink call is a ptrace stop,
// and Plasma and KWin repeat the same lookups on read-only system paths thousands of times a second (every .desktop
// file, the theme colour files...). This answers repeats of those lookups from a short-lived cache. Nothing in the
// desktop is patched; paths outside the read-only prefixes below are never cached.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <stdarg.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SLOTS 32768
#define WAYS 4
#define TTL_MS 6000
#define PATH_MAX_C 200

enum { K_STATX, K_STAT, K_LSTAT, K_ACCESS, K_READLINK };

struct ent {
    uint64_t hash;
    int64_t when;
    int kind, a, b, err, len;
    char path[PATH_MAX_C];
    union { struct statx sx; struct stat st; char link[PATH_MAX_C]; } v;
};

static struct ent *tab;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static int off;
static int stats_on;
static long n_hit, n_miss, n_rel, n_prefix, n_sys[8];
static char sample[12][120];
static int nsample;
static int64_t last_dump;

static void dump_stats(int64_t now) {
    if (!stats_on || now - last_dump < 5000) return;
    last_dump = now;
    char name[64];
    snprintf(name, sizeof name, "/dev/shm/boxfs-%d.txt", (int)getpid());
    FILE *f = fopen(name, "w");
    if (!f) return;
    fprintf(f, "hit %ld miss %ld relative %ld otherprefix %ld syscall(statx/access/readlink/fstatat)=%ld/%ld/%ld/%ld\n",
            n_hit, n_miss, n_rel, n_prefix, n_sys[0], n_sys[1], n_sys[2], n_sys[3]);
    for (int i = 0; i < nsample; i++) fprintf(f, "  uncached: %s\n", sample[i]);
    fclose(f);
}

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC_COARSE, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void note(const char *p, int rel) {
    if (rel) n_rel++; else n_prefix++;
    if (stats_on && nsample < 12 && p) {
        for (int i = 0; i < nsample; i++) if (!strncmp(sample[i], p, 119)) return;
        snprintf(sample[nsample++], 120, "%s", p);
    }
}

// KDE's service cache (KSycoca) re-stats every .desktop file of every application directory in each KDE process every
// 1.5 s, and rebuilds the cache if anything looks newer. KDE exports the interval as a variable for its tests; stretch it.
// The library may be loaded after this one, so keep looking until the variable is found.
static int *sycoca_ms;
static int sycoca_set;
static void tune_sycoca(void) {
    if (sycoca_set) return;
    if (!sycoca_ms) sycoca_ms = dlsym(RTLD_DEFAULT, "ksycoca_ms_between_checks");
    if (!sycoca_ms) return;
    const char *v = getenv("BOXFS_SYCOCA_MS");
    *sycoca_ms = v ? atoi(v) : 600000;
    sycoca_set = 1;
}

static int cacheable(const char *p) {
    tune_sycoca();
    if (off || !p) return 0;
    if (p[0] != '/') { note(p, 1); return 0; }
    size_t n = strlen(p);
    if (n >= PATH_MAX_C) return 0;
    int ok = 0;
    ok = !strncmp(p, "/usr/", 5) || !strncmp(p, "/opt/", 5) || !strncmp(p, "/lib/", 5) || !strncmp(p, "/etc/", 5) ||
           !strncmp(p, "/root/.local/share/", 19);
    if (!ok) note(p, 0);
    return ok;
}

static uint64_t hash(int kind, int a, int b, const char *p) {
    uint64_t h = 1469598103934665603ULL ^ (uint64_t)(kind * 31 + a * 7 + b);
    for (; *p; p++) h = (h ^ (unsigned char)*p) * 1099511628211ULL;
    return h;
}

static struct ent *find(uint64_t h, int kind, int a, int b, const char *p, int64_t now) {
    if (!tab) return NULL;
    struct ent *base = &tab[(h % SLOTS) & ~(uint64_t)(WAYS - 1)];
    for (int i = 0; i < WAYS; i++) {
        struct ent *e = &base[i];
        if (e->when && e->hash == h && e->kind == kind && e->a == a && e->b == b && now - e->when < TTL_MS &&
            !strcmp(e->path, p)) return e;
    }
    return NULL;
}

// Pick the empty or oldest entry of the set.
static struct ent *slot(uint64_t h) {
    if (!tab) {
        tab = calloc(SLOTS, sizeof(struct ent));
        if (!tab) return NULL;
    }
    struct ent *base = &tab[(h % SLOTS) & ~(uint64_t)(WAYS - 1)], *best = base;
    for (int i = 0; i < WAYS; i++) if (base[i].when < best->when) best = &base[i];
    return best;
}

static void fill(struct ent *e, uint64_t h, int kind, int a, int b, const char *p, int err, int64_t now) {
    // Entries made together (at start-up) must not expire together, or every TTL a wave of lookups reaches proot at once.
    e->hash = h; e->kind = kind; e->a = a; e->b = b; e->err = err; e->when = now - (int64_t)(h % (TTL_MS / 2));
    strcpy(e->path, p);
}

__attribute__((constructor)) static void init(void) { off = getenv("BOXFS_OFF") != NULL; stats_on = getenv("BOXFS_STATS") != NULL; }

int statx(int dirfd, const char *path, int flags, unsigned mask, struct statx *out) {
    static int (*real)(int, const char *, int, unsigned, struct statx *);
    if (!real) *(void **)&real = dlsym(RTLD_NEXT, "statx");
    if (!cacheable(path)) return real(dirfd, path, flags, mask, out);
    uint64_t h = hash(K_STATX, flags, (int)mask, path);
    int64_t now = now_ms();
    pthread_mutex_lock(&mu);
    struct ent *e = find(h, K_STATX, flags, (int)mask, path, now);
    dump_stats(now);
    if (e) {
        n_hit++;
        int err = e->err;
        if (!err) *out = e->v.sx;
        pthread_mutex_unlock(&mu);
        if (err) { errno = err; return -1; }
        return 0;
    }
    n_miss++;
    pthread_mutex_unlock(&mu);
    struct statx tmp;
    int r = real(dirfd, path, flags, mask, &tmp);
    int err = r ? errno : 0;
    if (!r || err == ENOENT || err == ENOTDIR) {
        pthread_mutex_lock(&mu);
        if ((e = slot(h))) { fill(e, h, K_STATX, flags, (int)mask, path, err, now); if (!r) e->v.sx = tmp; }
        pthread_mutex_unlock(&mu);
    }
    if (!r) *out = tmp;
    errno = err;
    return r;
}

static int stat_common(int kind, const char *path, struct stat *out, const char *sym) {
    static int (*rs)(const char *, struct stat *), (*rl)(const char *, struct stat *);
    int (**real)(const char *, struct stat *) = kind == K_STAT ? &rs : &rl;
    if (!*real) *(void **)real = dlsym(RTLD_NEXT, sym);
    if (!cacheable(path)) return (*real)(path, out);
    uint64_t h = hash(kind, 0, 0, path);
    int64_t now = now_ms();
    pthread_mutex_lock(&mu);
    struct ent *e = find(h, kind, 0, 0, path, now);
    dump_stats(now);
    if (e) {
        n_hit++;
        int err = e->err;
        if (!err) *out = e->v.st;
        pthread_mutex_unlock(&mu);
        if (err) { errno = err; return -1; }
        return 0;
    }
    n_miss++;
    pthread_mutex_unlock(&mu);
    struct stat tmp;
    int r = (*real)(path, &tmp);
    int err = r ? errno : 0;
    if (!r || err == ENOENT || err == ENOTDIR) {
        pthread_mutex_lock(&mu);
        if ((e = slot(h))) { fill(e, h, kind, 0, 0, path, err, now); if (!r) e->v.st = tmp; }
        pthread_mutex_unlock(&mu);
    }
    if (!r) *out = tmp;
    errno = err;
    return r;
}

int stat(const char *path, struct stat *out) { return stat_common(K_STAT, path, out, "stat"); }
int lstat(const char *path, struct stat *out) { return stat_common(K_LSTAT, path, out, "lstat"); }

int faccessat(int dirfd, const char *path, int mode, int flags) {
    static int (*real)(int, const char *, int, int);
    if (!real) *(void **)&real = dlsym(RTLD_NEXT, "faccessat");
    if (!cacheable(path)) return real(dirfd, path, mode, flags);
    uint64_t h = hash(K_ACCESS, mode, flags, path);
    int64_t now = now_ms();
    pthread_mutex_lock(&mu);
    struct ent *e = find(h, K_ACCESS, mode, flags, path, now);
    dump_stats(now);
    if (e) {
        n_hit++;
        int err = e->err;
        pthread_mutex_unlock(&mu);
        if (err) { errno = err; return -1; }
        return 0;
    }
    n_miss++;
    pthread_mutex_unlock(&mu);
    int r = real(dirfd, path, mode, flags);
    int err = r ? errno : 0;
    if (!r || err == ENOENT || err == EACCES || err == ENOTDIR) {
        pthread_mutex_lock(&mu);
        if ((e = slot(h))) fill(e, h, K_ACCESS, mode, flags, path, err, now);
        pthread_mutex_unlock(&mu);
    }
    errno = err;
    return r;
}

int access(const char *path, int mode) { return faccessat(AT_FDCWD, path, mode, 0); }

ssize_t readlink(const char *path, char *buf, size_t size) {
    static ssize_t (*real)(const char *, char *, size_t);
    if (!real) *(void **)&real = dlsym(RTLD_NEXT, "readlink");
    if (!cacheable(path)) return real(path, buf, size);
    uint64_t h = hash(K_READLINK, 0, 0, path);
    int64_t now = now_ms();
    pthread_mutex_lock(&mu);
    struct ent *e = find(h, K_READLINK, 0, 0, path, now);
    dump_stats(now);
    if (e) {
        n_hit++;
        int err = e->err;
        ssize_t n = e->len;
        if (!err) { if ((size_t)n > size) n = size; memcpy(buf, e->v.link, n); }
        pthread_mutex_unlock(&mu);
        if (err) { errno = err; return -1; }
        return n;
    }
    n_miss++;
    pthread_mutex_unlock(&mu);
    char tmp[PATH_MAX_C];
    ssize_t r = real(path, tmp, sizeof tmp);
    int err = r < 0 ? errno : 0;
    if ((r >= 0 && r < (ssize_t)sizeof tmp) || err == ENOENT || err == EINVAL) {
        pthread_mutex_lock(&mu);
        if ((e = slot(h))) { fill(e, h, K_READLINK, 0, 0, path, err, now); if (r >= 0) { e->len = r; memcpy(e->v.link, tmp, r); } }
        pthread_mutex_unlock(&mu);
    }
    if (r >= 0) { ssize_t n = r > (ssize_t)size ? (ssize_t)size : r; memcpy(buf, tmp, n); r = n; }
    errno = err;
    return r;
}

ssize_t readlinkat(int dirfd, const char *path, char *buf, size_t size) {
    static ssize_t (*real)(int, const char *, char *, size_t);
    if (!real) *(void **)&real = dlsym(RTLD_NEXT, "readlinkat");
    if (path[0] == '/') return readlink(path, buf, size);
    return real(dirfd, path, buf, size);
}

// Count calls that reach the kernel through syscall() or fstatat(), which this library does not cache (BOXFS_STATS only).
long syscall(long nr, ...) {
    static long (*real)(long, ...);
    if (!real) *(void **)&real = dlsym(RTLD_NEXT, "syscall");
    va_list ap;
    va_start(ap, nr);
    long a[6];
    for (int i = 0; i < 6; i++) a[i] = va_arg(ap, long);
    va_end(ap);
    if (stats_on) {
        if (nr == SYS_statx) n_sys[0]++;
        else if (nr == SYS_faccessat) n_sys[1]++;
        else if (nr == SYS_readlinkat) n_sys[2]++;
        else if (nr == SYS_newfstatat) n_sys[3]++;
        dump_stats(now_ms());
    }
    return real(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
}

int fstatat(int dirfd, const char *path, struct stat *out, int flags) {
    static int (*real)(int, const char *, struct stat *, int);
    if (!real) *(void **)&real = dlsym(RTLD_NEXT, "fstatat");
    if (stats_on) { n_sys[3]++; if (path[0] != '/') note(path, 1); dump_stats(now_ms()); }
    return real(dirfd, path, out, flags);
}

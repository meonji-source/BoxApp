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
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SLOTS 8192
#define TTL_MS 3000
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

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC_COARSE, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int cacheable(const char *p) {
    if (off || !p || p[0] != '/') return 0;
    size_t n = strlen(p);
    if (n >= PATH_MAX_C) return 0;
    return !strncmp(p, "/usr/", 5) || !strncmp(p, "/opt/", 5) || !strncmp(p, "/lib/", 5) ||
           !strncmp(p, "/root/.local/share/", 19);
}

static uint64_t hash(int kind, int a, int b, const char *p) {
    uint64_t h = 1469598103934665603ULL ^ (uint64_t)(kind * 31 + a * 7 + b);
    for (; *p; p++) h = (h ^ (unsigned char)*p) * 1099511628211ULL;
    return h;
}

static struct ent *find(uint64_t h, int kind, int a, int b, const char *p, int64_t now) {
    if (!tab) return NULL;
    struct ent *e = &tab[h % SLOTS];
    if (e->when && e->hash == h && e->kind == kind && e->a == a && e->b == b && now - e->when < TTL_MS &&
        !strcmp(e->path, p)) return e;
    return NULL;
}

static struct ent *slot(uint64_t h) {
    if (!tab) {
        tab = calloc(SLOTS, sizeof(struct ent));
        if (!tab) return NULL;
    }
    return &tab[h % SLOTS];
}

static void fill(struct ent *e, uint64_t h, int kind, int a, int b, const char *p, int err, int64_t now) {
    e->hash = h; e->kind = kind; e->a = a; e->b = b; e->err = err; e->when = now;
    strcpy(e->path, p);
}

__attribute__((constructor)) static void init(void) { off = getenv("BOXFS_OFF") != NULL; }

int statx(int dirfd, const char *path, int flags, unsigned mask, struct statx *out) {
    static int (*real)(int, const char *, int, unsigned, struct statx *);
    if (!real) *(void **)&real = dlsym(RTLD_NEXT, "statx");
    if (!cacheable(path)) return real(dirfd, path, flags, mask, out);
    uint64_t h = hash(K_STATX, flags, (int)mask, path);
    int64_t now = now_ms();
    pthread_mutex_lock(&mu);
    struct ent *e = find(h, K_STATX, flags, (int)mask, path, now);
    if (e) {
        int err = e->err;
        if (!err) *out = e->v.sx;
        pthread_mutex_unlock(&mu);
        if (err) { errno = err; return -1; }
        return 0;
    }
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
    if (e) {
        int err = e->err;
        if (!err) *out = e->v.st;
        pthread_mutex_unlock(&mu);
        if (err) { errno = err; return -1; }
        return 0;
    }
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
    if (e) {
        int err = e->err;
        pthread_mutex_unlock(&mu);
        if (err) { errno = err; return -1; }
        return 0;
    }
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
    if (e) {
        int err = e->err;
        ssize_t n = e->len;
        if (!err) { if ((size_t)n > size) n = size; memcpy(buf, e->v.link, n); }
        pthread_mutex_unlock(&mu);
        if (err) { errno = err; return -1; }
        return n;
    }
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

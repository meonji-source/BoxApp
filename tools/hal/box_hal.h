/* Box HAL: what a program is told about the GPU, decided in ONE table and logged in ONE file.
 *
 *   table  hal_table[consumer][question]   below; the only place a rule lives. boxld and boxgbm both ask it (hal_ask).
 *   log    /tmp/box-hal.log in the guest   one line per (process, question, answer):
 *            pid 123 chromium  fd_rdev                -> 0:0                 [table]
 *   change BOX_HAL="chromium.fd_rdev=226:128,kwin.egl_ext=real"   (consumer or * , question, value) overrides a cell for one run, no rebuild.
 *
 * A rule that changes what a program sees is a cell here, never an `if` in boxld.c / boxgbm.c. Consumers are told apart by the executable's
 * name; the library asking is told apart by the path of the library (zink, libEGL).
 * Serves boxld (freestanding, no libc: define HAL_FREESTANDING first) and boxgbm (libc). */
#ifndef BOX_HAL_H
#define BOX_HAL_H

#define HAL_LOG_MAX 60

#define HAL_DEFAULT  "default"
#define HAL_KWIN     "kwin"
#define HAL_CHROMIUM "chromium"
#define HAL_ZINK     "zink"      /* Mesa's gallium driver, inside whatever process loaded it */
#define HAL_EGL      "libEGL"    /* Mesa's EGL front end (ANGLE's in Chromium's GPU process) */

/* Who is asking: by executable name. */
enum { HAL_C_DEFAULT, HAL_C_KWIN, HAL_C_CHROMIUM, HAL_NC };
/* What they ask.
 * A value "A|B" means: A when the GPU has its DRM identity, B when it does not. The identity is there when the Vulkan layer VK_LAYER_BOX_drm is
 * installed (Zink can then find Turnip by the node's number), which is when /usr/share/vulkan/implicit_layer.d/box_drm.json exists (the app writes
 * it only when libboxvk.so is in the APK) and BOX_NO_VKDRM is unset. B is the older per-program workaround. */
enum {
    HAL_Q_FD_RDEV,     /* st_rdev of the stand-in render node as seen through an open fd:  226:128 | 0:0 */
    HAL_Q_FAKE_DEV,    /* drmGetDevice2 on the stand-in fd:  zink = fake device for Zink callers only | none = real libdrm answer | all */
    HAL_Q_EGL_EXT,     /* EGL device extension string:  drm = lists the DRM extensions | real = Mesa's own */
    HAL_Q_NODE_STAT,   /* stat() of the path handed to Zink:  file = regular file | real */
    HAL_Q_INTERPOSE,   /* boxgbm's replacement libdrm/EGL/stat functions:  on | off = every one passes straight to the real function, nothing else runs */
    HAL_Q_PRELOAD,     /* boxld keeps libboxgbm.so in LD_PRELOAD:  full | none = taken out for this program (the functions are then not even present) */
    HAL_Q_PATH_RDEV,   /* st_rdev of the render node when stat()ed by path (KWin builds its dmabuf feedback from it):  226:128 | 0:0 */
    HAL_Q_INJECT,      /* boxld puts /nb/libboxgbm.so in the LD_PRELOAD of every program that lacks it:  on | off */
    HAL_NQ
};
static const char *const hal_cname[HAL_NC] = { HAL_DEFAULT, HAL_KWIN, HAL_CHROMIUM };
static const char *const hal_qname[HAL_NQ] = { "fd_rdev", "fake_dev", "egl_ext", "node_stat", "interpose", "preload", "path_rdev", "inject" };

/* The rules. Row = consumer, column = question. Why each non-default cell is what it is:
 *  chromium.fd_rdev=0:0   ANGLE reads the device number through the fd; 226:128 makes it take a DRM path the stand-in cannot serve.
 *  chromium.fake_dev=none Chromium's libdrm callers must not get the fake device (it would reach ANGLE's EGL); with the layer nobody gets one.
 *  chromium.interpose=off Chromium is not meant to see boxgbm's replacement functions at all.
 *  chromium.fd_rdev=226:128|0:0   226:128 like everyone once the layer is there; 0:0 (the old workaround) without it.
 *  kwin.fd_rdev=0:0|226:128       with the layer KWin sees 0:0 through the fd and Chromium then composes on the GPU (measured: with 226:128 for
 *                                 KWin too, Chromium falls back to software compositing); everything else keeps 226:128.
 *  default/kwin.fake_dev=none|zink  no fake device once the layer is there; the fake Zink device without it.
 *  kwin.egl_ext=drm       KWin checks the extension string before asking for the render node. */
static const char *const hal_table[HAL_NC][HAL_NQ] = {
    /*              fd_rdev    fake_dev  egl_ext  node_stat interpose preload path_rdev inject */
    /* default  */ { "226:128", "none|zink", "real", "file", "on",   "full",  "226:128", "on" },
    /* kwin     */ { "0:0|226:128", "none|zink", "drm", "file", "on", "full",  "226:128", "on" },
    /* chromium */ { "226:128|0:0", "none", "real", "file", "off",    "full",  "226:128", "on" },
};

/* Resolves "A|B" (see above): A with the identity layer, B without; a value without | is the same either way. buf holds the result. */
static const char *hal_pick(const char *v, int layer, char *buf, unsigned cap) {
    const char *bar = v; while (*bar && *bar != '|') bar++;
    if (!*bar) return v;
    const char *from = layer ? v : bar + 1, *to = layer ? bar : bar + 1; unsigned n = 0;
    if (!layer) while (to[n]) n++; else n = (unsigned)(bar - v);
    if (n + 1 > cap) n = cap - 1;
    for (unsigned i = 0; i < n; i++) buf[i] = from[i];
    buf[n] = 0;
    return buf;
}
static int hal_streq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int hal_prefix(const char *s, const char *p) { while (*p) { if (*s++ != *p++) return 0; } return 1; }

/* The consumer for a program path (basename match, like the old per-program ifs). */
static int hal_consumer_of(const char *path) {
    const char *b = path;
    for (const char *q = path; *q; q++) if (*q == '/') b = q + 1;
    if (hal_prefix(b, "chrom")) return HAL_C_CHROMIUM;
    if (hal_prefix(b, "kwin")) return HAL_C_KWIN;
    return HAL_C_DEFAULT;
}

/* The answer for (consumer, question): the override in `ovr` (the BOX_HAL value, may be NULL) wins over the table. *how says which.
 * Value is copied into buf (cap >= 2) because the override string is not NUL-terminated per item. */
static const char *hal_ask(int c, int q, const char *ovr, char *buf, unsigned cap, const char **how) {
    const char *r = hal_table[c][q];
    *how = "table";
    for (const char *p = ovr; p && *p; ) {
        const char *item = p, *e = p;
        while (*e && *e != ',') e++;
        p = *e ? e + 1 : e;
        const char *dot = item; while (dot < e && *dot != '.') dot++;
        const char *eq = dot; while (eq < e && *eq != '=') eq++;
        if (dot >= e || eq >= e) continue;
        const char *cn = hal_cname[c]; unsigned i = 0;
        int cmatch = (dot - item == 1 && *item == '*');
        if (!cmatch) { while (cn[i] && item + i < dot && item[i] == cn[i]) i++; cmatch = !cn[i] && item + i == dot; }
        const char *qn = hal_qname[q]; i = 0;
        while (qn[i] && dot + 1 + i < eq && dot[1 + i] == qn[i]) i++;
        if (!cmatch || qn[i] || dot + 1 + i != eq) continue;
        unsigned n = 0; for (const char *v = eq + 1; v < e && n + 1 < cap; v++) buf[n++] = *v;
        buf[n] = 0; r = buf; *how = "BOX_HAL override";
    }
    return r;
}

#ifndef HAL_FREESTANDING
#include <stdio.h>
#include <unistd.h>
#include <string.h>
static inline void hal_log(const char *consumer, const char *question, const char *answer, const char *rule) {
    static int n;
    static char seen[24][160];                       /* the same decision is logged once per process, however often it is asked */
    char line[160];
    FILE *f;
    snprintf(line, sizeof line, "%-8s %-22s -> %-34s [%s]", consumer, question, answer, rule);
    for (int i = 0; i < n && i < 24; i++) if (!strcmp(seen[i], line)) return;
    if (n >= HAL_LOG_MAX) return;
    if (n < 24) snprintf(seen[n], sizeof seen[n], "%s", line);
    n++;
    if (!(f = fopen("/tmp/box-hal.log", "a"))) return;
    fprintf(f, "pid %d %s\n", (int)getpid(), line);
    fclose(f);
}
#endif
#endif

/* Box HAL, step 1: every decision about what a program is told about the device is written to one place, /tmp/box-hal.log in the guest.
 *
 *   pid 123 chromium  fd_rdev                -> 0:0                 [boxld: chromium sees no device number through the stand-in fd]
 *   pid 123 zink      drmGetDevice2          -> real libdrm answer  [boxgbm: not a fake for chromium]
 *
 * One line per (process, question, answer), at most HAL_LOG_MAX lines per process. Nothing else may decide silently: a new rule that
 * changes what a program sees calls hal_log() with the rule's name, so that "why does X see Y" is answered by reading this file.
 * The same header serves boxld (freestanding, no libc: HAL_FREESTANDING, it supplies hal_write_line()) and boxgbm (libc). */
#ifndef BOX_HAL_H
#define BOX_HAL_H

#define HAL_LOG_MAX 60

/* The consumers a rule can name. Programs are told apart by their executable's name, library callers by the path of the library. */
#define HAL_DEFAULT  "default"
#define HAL_KWIN     "kwin"
#define HAL_CHROMIUM "chromium"
#define HAL_ZINK     "zink"      /* Mesa's gallium driver, inside whatever process loaded it */
#define HAL_EGL      "libEGL"    /* Mesa's EGL front end (ANGLE's in Chromium's GPU process) */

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

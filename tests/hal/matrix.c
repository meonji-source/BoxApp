/* Prints every cell of the HAL table (consumer x question) and what BOX_HAL overrides do to it. tests/hal/run.sh compares the output with
 * tests/hal/expected.txt: a changed rule is a changed line there, reviewed like any other change. Built twice, with and without
 * HAL_FREESTANDING, because boxld and boxgbm include the same header in those two modes. */
#include <stdio.h>
#ifndef HAL_FREESTANDING
#include <stdlib.h>
#endif
#include "../../tools/hal/box_hal.h"

static void cell(int c, int q, const char *ovr) {
    char buf[24], with[24], without[24]; const char *how;
    const char *r = hal_ask(c, q, ovr, buf, sizeof buf, &how);
    printf("%-8s %-10s = layer:%-8s no-layer:%-8s [%s]%s%s\n", hal_cname[c], hal_qname[q], hal_pick(r, 1, with, sizeof with), hal_pick(r, 0, without, sizeof without), how, ovr ? "  BOX_HAL=" : "", ovr ? ovr : "");
}
int main(void) {
    for (int c = 0; c < HAL_NC; c++) for (int q = 0; q < HAL_NQ; q++) cell(c, q, 0);
    puts("-- overrides");
    cell(HAL_C_CHROMIUM, HAL_Q_FD_RDEV, "chromium.fd_rdev=226:128");
    cell(HAL_C_KWIN, HAL_Q_FD_RDEV, "chromium.fd_rdev=226:128");          /* other consumer: unchanged */
    cell(HAL_C_KWIN, HAL_Q_EGL_EXT, "*.egl_ext=real");
    cell(HAL_C_DEFAULT, HAL_Q_FAKE_DEV, "kwin.egl_ext=real,*.fake_dev=all");   /* several, wildcard consumer */
    cell(HAL_C_CHROMIUM, HAL_Q_NODE_STAT, "chromium.node_stat=real,chromium.node_stat=file");   /* later wins */
    cell(HAL_C_DEFAULT, HAL_Q_FD_RDEV, "junk,=,x.=,.y=1");                /* malformed items are ignored */
    puts("-- consumers by program path");
    const char *progs[] = { "/usr/bin/chromium", "/usr/lib/chromium/chrome", "/usr/bin/kwin_wayland", "/usr/bin/plasmashell", "kwin_wayland_wrapper", "/bin/sh" };
    for (unsigned i = 0; i < sizeof progs / sizeof *progs; i++) printf("%-28s -> %s\n", progs[i], hal_cname[hal_consumer_of(progs[i])]);
    return 0;
}

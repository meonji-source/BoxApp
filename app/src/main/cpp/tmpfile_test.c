#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
/* CI smoke test: apk-tools 3 saves downloads this way; proot --link2symlink must not break it. */
int main(void) {
    char p[64];
    unlink("out"); unlink("out.tmp");
    int fd = open(".", O_RDWR | O_TMPFILE, 0644);
    if (fd < 0) { printf("open O_TMPFILE: %s\n", strerror(errno)); return 1; }
    write(fd, "data\n", 5);
    snprintf(p, sizeof p, "/proc/self/fd/%d", fd);
    if (linkat(AT_FDCWD, p, AT_FDCWD, "out.tmp", AT_SYMLINK_FOLLOW)) { printf("linkat: %s\n", strerror(errno)); return 1; }
    if (rename("out.tmp", "out")) { printf("rename: %s\n", strerror(errno)); return 1; }
    puts(access("out", R_OK) ? "saved file is unreadable" : "OK");
    return 0;
}

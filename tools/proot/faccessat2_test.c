/* Static test: eaccess() on a path that exists only inside the guest. Run under proot -r ROOT. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "/etc/alpine-release";
    int r = faccessat(AT_FDCWD, path, R_OK, AT_EACCESS);   /* musl turns this into faccessat2 */
    printf("faccessat(AT_EACCESS) %s: %s\n", path, r == 0 ? "OK" : strerror(errno));
    return r != 0;
}

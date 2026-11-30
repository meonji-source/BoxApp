#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/syscall.h>

/* Static bionic executables need a 64-byte-aligned TLS segment. */
__attribute__((used)) __thread char tls_pad[64] __attribute__((aligned(64))) = {1};

static long now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000L + t.tv_nsec; }

int main(int argc, char **argv) {
    ((volatile char *)tls_pad)[0] = 2;
    if (argc < 2) { puts("usage: bench FILE"); return 2; }
    const char *p = argv[1];
    int n = argc > 2 ? atoi(argv[2]) : 100000;
    if (n < 1) n = 1;
    setvbuf(stdout, NULL, _IOLBF, 0);   /* stdout is a pipe: without this nothing shows until exit */
    printf("iterations: %d\n", n);
    struct stat st;
    if (stat(p, &st) != 0) { printf("setup error: cannot stat %s\n", p); return 1; }
    long t = now_ns();
    for (int i = 0; i < n; i++) stat(p, &st);
    printf("stat(path)        %ld ns/call\n", (now_ns() - t) / n);
    t = now_ns();
    for (int i = 0; i < n; i++) { int fd = open(p, O_RDONLY); if (fd < 0) { puts("open failed"); return 1; } close(fd); }
    printf("open+close(path)  %ld ns/call\n", (now_ns() - t) / n);
    t = now_ns();
    for (int i = 0; i < n; i++) syscall(__NR_getppid);
    printf("getppid (no path) %ld ns/call\n", (now_ns() - t) / n);
    return 0;
}

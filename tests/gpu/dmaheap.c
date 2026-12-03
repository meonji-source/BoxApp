/* Can this app allocate dma-bufs (the kind GPUs share)? Tries every heap in /dev/dma_heap, then ION. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <stdint.h>

struct heap_alloc { uint64_t len; uint32_t fd; uint32_t fd_flags; uint64_t heap_flags; };
#define HEAP_ALLOC _IOWR('H', 0x0, struct heap_alloc)

static void try_heap(const char *path) {
    int h = open(path, O_RDONLY | O_CLOEXEC);
    if (h < 0) { printf("%-34s open: %s\n", path, strerror(errno)); return; }
    struct heap_alloc a = { .len = 1 << 20, .fd = 0, .fd_flags = O_RDWR | O_CLOEXEC, .heap_flags = 0 };
    if (ioctl(h, HEAP_ALLOC, &a) < 0) { printf("%-34s open ok, alloc: %s\n", path, strerror(errno)); close(h); return; }
    void *m = mmap(0, a.len, PROT_READ | PROT_WRITE, MAP_SHARED, a.fd, 0);
    if (m == MAP_FAILED) printf("%-34s alloc ok (fd %u), mmap: %s\n", path, a.fd, strerror(errno));
    else { memset(m, 0x5a, a.len); printf("%-34s ALLOC + MMAP OK (1 MiB dma-buf)\n", path); munmap(m, a.len); }
    close(a.fd); close(h);
}

int main(void) {
    DIR *d = opendir("/dev/dma_heap");
    if (!d) printf("no /dev/dma_heap: %s\n", strerror(errno));
    else {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            char p[300]; snprintf(p, sizeof p, "/dev/dma_heap/%s", e->d_name);
            try_heap(p);
        }
        closedir(d);
    }
    int ion = open("/dev/ion", O_RDONLY);
    printf("/dev/ion                           %s\n", ion < 0 ? strerror(errno) : "opens (ION present)");
    return 0;
}

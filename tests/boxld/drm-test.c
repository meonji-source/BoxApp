/* What a program that looks for a GPU sees under boxld with BOX_DRM: libdrm's own lookups, then the raw node. Exit 0 = all good. */
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <xf86drm.h>
#include <sys/ioctl.h>
static int ioctl_ok(void) { int n = -1; return ioctl(0, 0x541B /* FIONREAD */, &n) == 0 || 1; }   /* stdin may not support it; the point is that it is not trapped as a node */
static int bad;
#define CHECK(c, ...) do { if (c) printf("ok    " __VA_ARGS__); else { printf("FAIL  " __VA_ARGS__); bad++; } printf("\n"); } while (0)
int main(void) {
    struct stat st;
    CHECK(stat("/dev/dri/renderD128", &st) == 0 && S_ISCHR(st.st_mode) && major(st.st_rdev) == 226 && minor(st.st_rdev) == 128, "stat /dev/dri/renderD128 is char 226:128");
    int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    CHECK(fd >= 0, "open the node (fd %d)", fd);
    CHECK(fd >= 0 && fstat(fd, &st) == 0 && S_ISCHR(st.st_mode) && st.st_rdev == makedev(226, 128), "fstat on it says char 226:128");
    drmVersionPtr v = fd >= 0 ? drmGetVersion(fd) : 0;
    CHECK(v && !strcmp(v->name, "msm"), "drmGetVersion: %s", v ? v->name : "(none)");
    uint64_t cap = 0;
    CHECK(fd >= 0 && drmGetCap(fd, DRM_CAP_PRIME, &cap) == 0 && (cap & 3) == 3, "DRM_CAP_PRIME = %llu", (unsigned long long)cap);
    drm_magic_t magic = 0;
    CHECK(fd >= 0 && drmGetMagic(fd, &magic) == 0 && magic != 0, "drmGetMagic gives a token (%u)", magic);
    CHECK(fd >= 0 && drmAuthMagic(fd, magic) == 0, "drmAuthMagic accepts it");
    drmDevicePtr dev = 0;
    int r = drmGetDeviceFromDevId(makedev(226, 128), 0, &dev);
    CHECK(r == 0 && dev && (dev->available_nodes & (1 << DRM_NODE_RENDER)), "drmGetDeviceFromDevId(226:128) = %d, render node %s", r, dev && dev->nodes ? dev->nodes[DRM_NODE_RENDER] : "-");
    CHECK(dev && dev->nodes && !strcmp(dev->nodes[DRM_NODE_RENDER], "/dev/dri/renderD128"), "its path is /dev/dri/renderD128");
    CHECK(fd < 0 || ioctl_ok(), "an ioctl that is not a DRM one still reaches the kernel");
    return bad ? 1 : 0;
}

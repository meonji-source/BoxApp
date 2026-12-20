/* The stand-in framebuffer in boxld (BOX_FB): /dev/fb0 as a character device with fbdev ioctls and a shared mapping, and the
 * firmware logo files under /sys/firmware/acpi/bgrt. Run as the guest's own program under boxld. */
#include <fcntl.h>
#include <linux/fb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static int bad;
#define CHECK(c, ...) do { if (c) printf("ok   " __VA_ARGS__); else { printf("FAIL " __VA_ARGS__); bad = 1; } printf("\n"); } while (0)

int main(void) {
    struct stat st;
    CHECK(stat("/dev/fb0", &st) == 0 && S_ISCHR(st.st_mode) && major(st.st_rdev) == 29 && minor(st.st_rdev) == 0, "stat /dev/fb0 is character device 29:0");
    CHECK(access("/dev/fb0", R_OK | W_OK) == 0, "access /dev/fb0");
    int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    CHECK(fd >= 0, "open /dev/fb0");
    if (fd < 0) return 1;
    CHECK(fstat(fd, &st) == 0 && S_ISCHR(st.st_mode) && major(st.st_rdev) == 29, "fstat of the descriptor is character device 29:0");
    struct fb_var_screeninfo v; struct fb_fix_screeninfo f;
    CHECK(ioctl(fd, FBIOGET_VSCREENINFO, &v) == 0 && v.xres == 64 && v.yres == 32 && v.bits_per_pixel == 32, "FBIOGET_VSCREENINFO %ux%u %ubpp", v.xres, v.yres, v.bits_per_pixel);
    CHECK(v.red.offset == 0 && v.green.offset == 8 && v.blue.offset == 16, "pixel bytes are R, G, B, A");
    CHECK(ioctl(fd, FBIOPUT_VSCREENINFO, &v) == 0, "FBIOPUT_VSCREENINFO");
    CHECK(ioctl(fd, FBIOGET_FSCREENINFO, &f) == 0 && f.smem_len == 64 * 32 * 4 && f.line_length == 64 * 4 && f.visual == FB_VISUAL_TRUECOLOR, "FBIOGET_FSCREENINFO len %u line %u", f.smem_len, f.line_length);
    CHECK(ioctl(fd, FBIOPAN_DISPLAY, &v) == 0, "FBIOPAN_DISPLAY");
    unsigned *p = mmap(0, f.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(p != MAP_FAILED, "mmap");
    if (p == MAP_FAILED) return 1;
    p[0] = 0x00112233; p[64 * 32 - 1] = 0x00445566;
    CHECK(p[0] == 0x00112233, "the mapping holds what was written");
    CHECK(ioctl(fd, 0x5401 /* TCGETS: not ours */, &v) == -1, "other ioctls still reach the kernel");
    char b[64]; int g = open("/sys/firmware/acpi/bgrt/image", O_RDONLY);
    CHECK(g >= 0 && read(g, b, 2) == 2 && b[0] == 'B' && b[1] == 'M', "bgrt/image is a BMP");
    int x = open("/sys/firmware/acpi/bgrt/xoffset", O_RDONLY); int n = x >= 0 ? read(x, b, 63) : -1; if (n > 0) b[n] = 0;
    CHECK(n > 0 && atoi(b) == 24, "bgrt/xoffset is 24");
    return bad;
}

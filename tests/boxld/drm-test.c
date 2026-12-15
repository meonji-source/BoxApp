/* What a program that looks for a GPU sees under boxld with BOX_DRM: libdrm's own lookups, the raw node, and the widened
 * ioctl surface (mode objects, dumb buffers, prime, syncobjs). Exit 0 = all good.
 * The device number seen through an open fd depends on the guest program's basename (boxld's decision table):
 * kwin_wayland keeps 226:128; every other program gets 0:0 so Zink takes the first Vulkan GPU. */
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm/drm_fourcc.h>

static int bad;
#define CHECK(c, ...) do { if (c) printf("ok    " __VA_ARGS__); else { printf("FAIL  " __VA_ARGS__); bad++; } printf("\n"); } while (0)

int main(int argc, char **argv) {
    struct stat st;
    const char *b = argv[0] ? argv[0] : "?"; const char *q = strrchr(b, '/'); if (q) b = q + 1;
    int fdmaj = strcmp(b, "kwin_wayland") ? 0 : 226, fdmin = strcmp(b, "kwin_wayland") ? 0 : 128;

    CHECK(stat("/dev/dri/renderD128", &st) == 0 && S_ISCHR(st.st_mode) && major(st.st_rdev) == 226 && minor(st.st_rdev) == 128, "stat /dev/dri/renderD128 is char 226:128");
    int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    CHECK(fd >= 0, "open the node (fd %d)", fd);
    CHECK(fd >= 0 && fstat(fd, &st) == 0 && S_ISCHR(st.st_mode) && major(st.st_rdev) == fdmaj && minor(st.st_rdev) == fdmin,
          "fstat through the fd says char %d:%d (guest %s)", fdmaj, fdmin, b);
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

    /* the widened ioctl surface, via libdrm's own wrappers where there are any */
    drmModeRes *res = fd >= 0 ? drmModeGetResources(fd) : 0;
    CHECK(res && res->count_crtcs == 1 && res->count_connectors == 1 && res->count_encoders == 1 &&
          res->max_width == 1920 && res->max_height == 1080,
          "GETRESOURCES: %d crtcs, %d connectors, %d encoders, max %dx%d",
          res ? res->count_crtcs : 0, res ? res->count_connectors : 0, res ? res->count_encoders : 0,
          res ? res->max_width : 0, res ? res->max_height : 0);
    drmModeConnector *conn = res ? drmModeGetConnector(fd, res->connectors[0]) : 0;
    CHECK(conn && conn->connection == 1 /* connected */ && conn->count_modes == 1 &&
          conn->modes[0].hdisplay == 1920 && conn->modes[0].vdisplay == 1080,
          "GETCONNECTOR: %s, mode %ux%u", conn ? (conn->connection == 1 ? "connected" : "disconnected") : "-",
          conn && conn->count_modes ? conn->modes[0].hdisplay : 0, conn && conn->count_modes ? conn->modes[0].vdisplay : 0);
    drmModeEncoder *enc = conn ? drmModeGetEncoder(fd, conn->encoder_id) : 0;
    CHECK(enc && enc->encoder_id == conn->encoder_id && enc->crtc_id == res->crtcs[0], "GETENCODER: id %u on crtc %u", enc ? enc->encoder_id : 0, enc ? enc->crtc_id : 0);
    drmModeCrtc *crtc = res ? drmModeGetCrtc(fd, res->crtcs[0]) : 0;
    CHECK(crtc && crtc->mode_valid && crtc->mode.hdisplay == 1920 && crtc->mode.vdisplay == 1080, "GETCRTC: mode %ux%u valid %u", crtc ? crtc->mode.hdisplay : 0, crtc ? crtc->mode.vdisplay : 0, crtc ? crtc->mode_valid : 0);
    drmModePlaneRes *pres = fd >= 0 ? drmModeGetPlaneResources(fd) : 0;
    CHECK(pres && pres->count_planes >= 1, "GETPLANERESOURCES: %d planes", pres ? pres->count_planes : 0);
    drmModePlane *plane = pres ? drmModeGetPlane(fd, pres->planes[0]) : 0;
    CHECK(plane && plane->count_formats >= 3, "GETPLANE: %d formats", plane ? plane->count_formats : 0);

    struct drm_mode_create_dumb cd; memset(&cd, 0, sizeof cd); cd.width = 64; cd.height = 64; cd.bpp = 32;
    CHECK(fd >= 0 && ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd) == 0 && cd.handle && cd.pitch >= 256 && cd.size >= 4096,
          "CREATE_DUMB: handle %u pitch %u size %llu", cd.handle, cd.pitch, (unsigned long long)cd.size);
    struct drm_mode_map_dumb md; memset(&md, 0, sizeof md); md.handle = cd.handle;
    CHECK(fd >= 0 && ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md) == 0, "MAP_DUMB: offset %llu", (unsigned long long)md.offset);
    void *mem = mmap(0, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, md.offset);
    CHECK(mem != MAP_FAILED, "mmap the dumb BO");
    if (mem != MAP_FAILED) { memset(mem, 0xAB, cd.size); CHECK(*(unsigned *)mem == 0xABABABABu, "wrote through the mapping"); munmap(mem, cd.size); }
    struct drm_prime_handle ph; memset(&ph, 0, sizeof ph); ph.handle = cd.handle;
    CHECK(fd >= 0 && ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph) == 0 && ph.fd >= 0, "PRIME_HANDLE_TO_FD: fd %d", ph.fd);
    struct drm_gem_flink gf; memset(&gf, 0, sizeof gf); gf.handle = cd.handle;
    CHECK(fd >= 0 && ioctl(fd, DRM_IOCTL_GEM_FLINK, &gf) == 0 && gf.name, "GEM_FLINK: name %u", gf.name);
    struct drm_gem_open go; memset(&go, 0, sizeof go); go.name = gf.name;
    CHECK(fd >= 0 && ioctl(fd, DRM_IOCTL_GEM_OPEN, &go) == 0 && go.handle == cd.handle, "GEM_OPEN: back to handle %u", go.handle);

    struct drm_mode_fb_cmd2 f2; memset(&f2, 0, sizeof f2);
    f2.width = 64; f2.height = 64; f2.pixel_format = DRM_FORMAT_XRGB8888; f2.handles[0] = cd.handle; f2.pitches[0] = cd.pitch;
    CHECK(fd >= 0 && ioctl(fd, DRM_IOCTL_MODE_ADDFB2, &f2) == 0 && f2.fb_id, "ADDFB2: fb %u", f2.fb_id);
    struct drm_mode_fb_cmd2 g2; memset(&g2, 0, sizeof g2); g2.fb_id = f2.fb_id;
    CHECK(fd >= 0 && ioctl(fd, DRM_IOCTL_MODE_GETFB2, &g2) == 0 && g2.width == 64 && g2.height == 64, "GETFB2: %ux%u fmt %x", g2.width, g2.height, g2.pixel_format);
    struct drm_mode_crtc_page_flip pf; memset(&pf, 0, sizeof pf); pf.crtc_id = res ? res->crtcs[0] : 1; pf.fb_id = f2.fb_id;
    CHECK(fd >= 0 && ioctl(fd, DRM_IOCTL_MODE_PAGE_FLIP, &pf) == 0, "PAGE_FLIP accepted");
    struct drm_mode_crtc sc2; memset(&sc2, 0, sizeof sc2); sc2.crtc_id = 1; sc2.fb_id = f2.fb_id; sc2.gamma_size = 256;
    CHECK(fd >= 0 && ioctl(fd, DRM_IOCTL_MODE_SETCRTC, &sc2) == 0, "SETCRTC accepted");

    struct drm_syncobj_create sc; memset(&sc, 0, sizeof sc);
    CHECK(fd >= 0 && ioctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &sc) == 0 && sc.handle, "SYNCOBJ_CREATE: handle %u", sc.handle);
    CHECK(fd >= 0 && ioctl(fd, DRM_IOCTL_SYNCOBJ_SIGNAL, &sc.handle) == 0, "SYNCOBJ_SIGNAL accepted");
    struct drm_syncobj_wait sw; memset(&sw, 0, sizeof sw);
    sw.count_handles = 1; sw.handles = (unsigned long long)(uintptr_t)&sc.handle;
    CHECK(fd >= 0 && ioctl(fd, DRM_IOCTL_SYNCOBJ_WAIT, &sw) == 0 && sw.first_signaled == 0, "SYNCOBJ_WAIT: all signalled");
    struct drm_syncobj_handle sh; memset(&sh, 0, sizeof sh); sh.handle = sc.handle;
    CHECK(fd >= 0 && ioctl(fd, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &sh) == 0 && sh.fd >= 0, "SYNCOBJ_HANDLE_TO_FD: fd %d", sh.fd);

    CHECK(fd >= 0 && ioctl(fd, DRM_IOCTL_SET_MASTER, &(unsigned){ 0 }) == -1, "SET_MASTER fails on a render node");
    if (fd >= 0) close(fd);
    return bad ? 1 : 0;
}
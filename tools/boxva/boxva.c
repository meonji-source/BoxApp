/*
 * boxva.c - guest VA-API driver that tunnels decode to Android MediaCodec
 *
 * Firefox (and other VA-API users) talk to this driver through libva.  The
 * driver forwards parameter sets and compressed frame data to the Box app
 * over an AF_UNIX socket (/tmp/box-media.sock, i.e. <rootfs>/tmp).  The app
 * decodes with AMediaCodec and returns the resulting NV12 dmabuf through
 * SCM_RIGHTS; vaExportSurfaceHandle() hands those fds back to Firefox, which
 * imports them as EGL dmabufs via zink.
 *
 * Only 8-bit profiles are offered for now (H.264 baseline/main/high, VP8,
 * VP9 profile 0).  10-bit and HEVC would need parameter-set reconstruction
 * that the VA buffers do not carry.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <va/va.h>
#include <va/va_backend.h>
#include <va/va_drmcommon.h>

#define BOX_SOCK_PATH   "/tmp/box-media.sock"

/* Trace file in the guest's /tmp (= <rootfs>/tmp), so the app side and the
 * host can see where the tunnel stops without attaching a debugger. */
static void trace(const char *fmt, ...)
{
    static FILE *f;
    va_list ap;
    if (!f) {
        f = fopen("/tmp/boxva-trace", "ae");
        if (!f)
            return;
    }
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fflush(f);
}

#define MSG_DECODE      1   /* guest -> app: picture buffers */
#define MSG_ACK         2   /* app -> guest: decode request accepted */
#define MSG_FRAME       3   /* app -> guest: decoded frame + dmabuf fd */
#define MSG_EOS         4   /* guest -> app: drain */
#define MSG_CLOSE       5   /* guest -> app: release session */

#define DRM_FORMAT_NV12 0x3231564e
#define DRM_FORMAT_R8   0x20203852
#define DRM_FORMAT_GR88 0x38385247

#define MAX_CONFIGS     16
#define MAX_CONTEXTS    16
#define MAX_SURFACES    128
#define MAX_BUFFERS     512
#define MAX_SLICES      64
#define MAX_FRAMES      32

/* ------------------------------------------------------------------ */
/* framing                                                            */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t type;
    uint32_t len;
} MsgHdr;

static int write_full(int fd, const void *buf, size_t len)
{
    const char *p = buf;
    while (len) {
        ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int read_full(int fd, void *buf, size_t len)
{
    char *p = buf;
    while (len) {
        ssize_t n = recv(fd, p, len, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR)
                continue;
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int send_msg(int fd, uint32_t type, const void *payload, uint32_t len,
                    int pass_fd)
{
    MsgHdr hdr = { type, len };
    size_t sent = 0;

    while (sent < sizeof(hdr)) {
        struct msghdr msg;
        struct iovec iov;
        char cbuf[CMSG_SPACE(sizeof(int))];
        ssize_t n;

        memset(&msg, 0, sizeof(msg));
        memset(cbuf, 0, sizeof(cbuf));
        iov.iov_base = (char *)&hdr + sent;
        iov.iov_len = sizeof(hdr) - sent;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        if (pass_fd >= 0) {
            struct cmsghdr *c;
            msg.msg_control = cbuf;
            msg.msg_controllen = sizeof(cbuf);
            c = CMSG_FIRSTHDR(&msg);
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            c->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(c), &pass_fd, sizeof(int));
        }
        n = sendmsg(fd, &msg, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        sent += (size_t)n;
        pass_fd = -1; /* fd travels once */
    }
    if (len && write_full(fd, payload, len))
        return -1;
    return 0;
}

/* returns 0 on success, -1 on eof/error; recv_fd gets an fd if one arrived */
static int recv_hdr(int fd, uint32_t *type, uint32_t *len, int *recv_fd)
{
    MsgHdr hdr;
    size_t got = 0;

    *recv_fd = -1;
    while (got < sizeof(hdr)) {
        struct msghdr msg;
        struct iovec iov;
        char cbuf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr *c;
        ssize_t n;

        memset(&msg, 0, sizeof(msg));
        memset(cbuf, 0, sizeof(cbuf));
        iov.iov_base = (char *)&hdr + got;
        iov.iov_len = sizeof(hdr) - got;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = cbuf;
        msg.msg_controllen = sizeof(cbuf);
        n = recvmsg(fd, &msg, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR)
                continue;
            return -1;
        }
        for (c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS &&
                c->cmsg_len >= CMSG_LEN(sizeof(int))) {
                int f;
                memcpy(&f, CMSG_DATA(c), sizeof(f));
                if (*recv_fd >= 0)
                    close(*recv_fd);
                *recv_fd = f;
            }
        }
        got += (size_t)n;
    }
    *type = hdr.type;
    *len = hdr.len;
    return 0;
}

/* ------------------------------------------------------------------ */
/* bit writer + H.264 parameter set reconstruction                    */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t cap;
    uint32_t acc;
    int nbits;
} BitWriter;

static void bw_put(BitWriter *bw, uint32_t v, int n)
{
    int i;
    for (i = n - 1; i >= 0; i--) {
        bw->acc = (bw->acc << 1) | ((v >> i) & 1);
        if (++bw->nbits == 8) {
            if (bw->len == bw->cap) {
                size_t ncap = bw->cap ? bw->cap * 2 : 128;
                uint8_t *nb = realloc(bw->buf, ncap);
                if (!nb)
                    abort();
                bw->buf = nb;
                bw->cap = ncap;
            }
            bw->buf[bw->len++] = (uint8_t)bw->acc;
            bw->acc = 0;
            bw->nbits = 0;
        }
    }
}

static void bw_ue(BitWriter *bw, uint32_t v)
{
    uint32_t x = v + 1;
    int n = 0;
    while ((x >> (n + 1)) != 0)
        n++;
    bw_put(bw, 0, n);
    bw_put(bw, x, n + 1);
}

static void bw_se(BitWriter *bw, int32_t v)
{
    uint32_t u = v <= 0 ? (uint32_t)(-v) * 2 : (uint32_t)v * 2 - 1;
    bw_ue(bw, u);
}

static void bw_trailing(BitWriter *bw)
{
    bw_put(bw, 1, 1);
    while (bw->nbits)
        bw_put(bw, 0, 1);
}

static void bw_free(BitWriter *bw)
{
    free(bw->buf);
    memset(bw, 0, sizeof(*bw));
}

/* RBSP -> NAL with emulation prevention bytes */
static uint8_t *h264_nal_from_rbsp(const uint8_t *rbsp, size_t len, int nal_hdr,
                                   size_t *out_len)
{
    uint8_t *out = malloc(len * 2 + 8);
    size_t i, o = 0;
    int zeros = 0;

    if (!out)
        abort();
    out[o++] = (uint8_t)nal_hdr;
    for (i = 0; i < len; i++) {
        uint8_t c = rbsp[i];
        if (zeros >= 2 && c <= 3) {
            out[o++] = 3;
            zeros = 0;
        }
        out[o++] = c;
        zeros = (c == 0) ? zeros + 1 : 0;
    }
    *out_len = o;
    return out;
}

static int h264_profile(const VAPictureParameterBufferH264 *p)
{
    if (p->bit_depth_luma_minus8 || p->bit_depth_chroma_minus8 ||
        p->pic_fields.bits.transform_8x8_mode_flag ||
        p->seq_fields.bits.chroma_format_idc != 1 ||
        p->seq_fields.bits.residual_colour_transform_flag)
        return 100;
    if (p->pic_fields.bits.entropy_coding_mode_flag)
        return 77;
    return 66;
}

static void h264_write_sps(BitWriter *bw, const VAPictureParameterBufferH264 *p)
{
    int profile = h264_profile(p);

    bw_put(bw, (uint32_t)profile, 8);
    bw_put(bw, 0, 8);   /* constraint flags + reserved */
    bw_put(bw, 51, 8);  /* level_idc: 5.1, safely >= any 8-bit stream */
    bw_ue(bw, 0);       /* seq_parameter_set_id */
    if (profile == 100) {
        bw_ue(bw, p->seq_fields.bits.chroma_format_idc);
        if (p->seq_fields.bits.chroma_format_idc == 3)
            bw_put(bw, p->seq_fields.bits.residual_colour_transform_flag, 1);
        bw_ue(bw, p->bit_depth_luma_minus8);
        bw_ue(bw, p->bit_depth_chroma_minus8);
        bw_put(bw, 0, 1); /* qpprime_y_zero_transform_bypass_flag */
        bw_put(bw, 0, 1); /* seq_scaling_matrix_present_flag */
    }
    bw_ue(bw, p->seq_fields.bits.log2_max_frame_num_minus4);
    bw_ue(bw, p->seq_fields.bits.pic_order_cnt_type);
    if (p->seq_fields.bits.pic_order_cnt_type == 0) {
        bw_ue(bw, p->seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4);
    } else if (p->seq_fields.bits.pic_order_cnt_type == 1) {
        bw_put(bw, p->seq_fields.bits.delta_pic_order_always_zero_flag, 1);
        bw_se(bw, 0);  /* offset_for_non_ref_pic */
        bw_se(bw, 0);  /* offset_for_top_to_bottom_field */
        bw_ue(bw, 0);  /* num_ref_frames_in_pic_order_cnt_cycle */
    }
    bw_ue(bw, p->num_ref_frames);
    bw_put(bw, p->seq_fields.bits.gaps_in_frame_num_value_allowed_flag, 1);
    bw_ue(bw, p->picture_width_in_mbs_minus1);
    bw_ue(bw, p->picture_height_in_mbs_minus1);
    bw_put(bw, p->seq_fields.bits.frame_mbs_only_flag, 1);
    if (!p->seq_fields.bits.frame_mbs_only_flag)
        bw_put(bw, p->seq_fields.bits.mb_adaptive_frame_field_flag, 1);
    bw_put(bw, p->seq_fields.bits.direct_8x8_inference_flag, 1);
    bw_put(bw, 0, 1); /* frame_cropping_flag: surfaces are coded size */
    bw_put(bw, 0, 1); /* vui_parameters_present_flag */
    bw_trailing(bw);
}

static void h264_write_pps(BitWriter *bw, const VAPictureParameterBufferH264 *p)
{
    bw_ue(bw, 0); /* pic_parameter_set_id */
    bw_ue(bw, 0); /* seq_parameter_set_id */
    bw_put(bw, p->pic_fields.bits.entropy_coding_mode_flag, 1);
    bw_put(bw, p->pic_fields.bits.pic_order_present_flag, 1);
    bw_ue(bw, 0); /* num_slice_groups_minus1 */
    bw_put(bw, p->pic_fields.bits.weighted_pred_flag, 1);
    bw_put(bw, p->pic_fields.bits.weighted_bipred_idc, 2);
    bw_se(bw, p->pic_init_qp_minus26);
    bw_se(bw, p->pic_init_qs_minus26);
    bw_se(bw, p->chroma_qp_index_offset);
    bw_put(bw, p->pic_fields.bits.deblocking_filter_control_present_flag, 1);
    bw_put(bw, p->pic_fields.bits.constrained_intra_pred_flag, 1);
    bw_put(bw, p->pic_fields.bits.redundant_pic_cnt_present_flag, 1);
    if (p->pic_fields.bits.transform_8x8_mode_flag) {
        bw_put(bw, 1, 1); /* transform_8x8_mode_flag */
        bw_put(bw, 0, 1); /* pic_scaling_matrix_present_flag */
        bw_se(bw, p->second_chroma_qp_index_offset);
    }
    bw_trailing(bw);
}

/* AnnexB SPS+PPS blob from the picture parameters of the first frame */
static uint8_t *h264_build_extradata(const VAPictureParameterBufferH264 *p,
                                     size_t *out_len)
{
    static const uint8_t startcode[4] = { 0, 0, 0, 1 };
    BitWriter bw;
    uint8_t *sps, *pps, *out;
    size_t slen, plen, o = 0;

    memset(&bw, 0, sizeof(bw));
    h264_write_sps(&bw, p);
    sps = h264_nal_from_rbsp(bw.buf, bw.len, 0x67, &slen);
    bw_free(&bw);

    memset(&bw, 0, sizeof(bw));
    h264_write_pps(&bw, p);
    pps = h264_nal_from_rbsp(bw.buf, bw.len, 0x68, &plen);
    bw_free(&bw);

    out = malloc(4 + slen + 4 + plen);
    if (!out)
        abort();
    memcpy(out + o, startcode, 4);
    o += 4;
    memcpy(out + o, sps, slen);
    o += slen;
    memcpy(out + o, startcode, 4);
    o += 4;
    memcpy(out + o, pps, plen);
    o += plen;
    free(sps);
    free(pps);
    *out_len = o;
    return out;
}

/* ------------------------------------------------------------------ */
/* wire buffer                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t *p;
    size_t len;
    size_t cap;
} Buf;

static void buf_need(Buf *b, size_t n)
{
    if (b->len + n <= b->cap)
        return;
    size_t ncap = b->cap ? b->cap : 8192;
    while (ncap < b->len + n)
        ncap *= 2;
    uint8_t *np = realloc(b->p, ncap);
    if (!np)
        abort();
    b->p = np;
    b->cap = ncap;
}

static void buf_u32(Buf *b, uint32_t v)
{
    buf_need(b, 4);
    memcpy(b->p + b->len, &v, 4);
    b->len += 4;
}

static void buf_u64(Buf *b, uint64_t v)
{
    buf_need(b, 8);
    memcpy(b->p + b->len, &v, 8);
    b->len += 8;
}

static void buf_bytes(Buf *b, const void *p, size_t n)
{
    buf_need(b, n);
    if (n)
        memcpy(b->p + b->len, p, n);
    b->len += n;
}

/* ------------------------------------------------------------------ */
/* state                                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    int used;
    VAProfile profile;
    VAEntrypoint entrypoint;
    int rt_format;
} BoxConfig;

typedef struct {
    int used;
    VABufferType type;
    unsigned size;
    unsigned num_elements;
    VAContextID context;
    void *data;
} BoxBuffer;

typedef struct {
    int used;
    int width;
    int height;
    int format;
    VAContextID ctx;
    int have_frame;
    int failed;
    int fd;
    uint32_t fourcc;
    uint32_t fwidth, fheight;
    uint32_t y_stride, uv_stride;
    uint32_t y_off, uv_off;
} BoxSurface;

typedef struct {
    uint64_t pts;
    VASurfaceID surface;
    int used;
} BoxPtsMap;

typedef struct {
    int used;
    VAContextID id;
    VAConfigID config;
    VAProfile profile;
    int width;
    int height;
    int sock;
    uint64_t next_pts;
    /* picture being assembled between BeginPicture and EndPicture */
    int target;
    uint8_t *pic;
    uint32_t pic_len;
    VABufferType pic_type;
    uint8_t *iq;
    uint32_t iq_len;
    struct {
        uint8_t *data;
        uint32_t len;
    } slices[MAX_SLICES];
    int nslices;
    int have_extradata;
    /* decoded frames waiting for their surface */
    BoxPtsMap map[64];
} BoxContext;

static BoxConfig g_configs[MAX_CONFIGS];
static BoxContext g_contexts[MAX_CONTEXTS];
static BoxSurface g_surfaces[MAX_SURFACES];
static BoxBuffer g_buffers[MAX_BUFFERS];
static int g_terminated;

static BoxContext *ctx_by_id(VAContextID id)
{
    int i;
    for (i = 0; i < MAX_CONTEXTS; i++)
        if (g_contexts[i].used && g_contexts[i].id == id)
            return &g_contexts[i];
    return NULL;
}

static BoxSurface *surface_by_id(VASurfaceID id)
{
    if (id < MAX_SURFACES && g_surfaces[id].used)
        return &g_surfaces[id];
    return NULL;
}

static void ctx_reset_picture(BoxContext *c)
{
    int i;
    free(c->pic);
    c->pic = NULL;
    c->pic_len = 0;
    c->pic_type = 0;
    free(c->iq);
    c->iq = NULL;
    c->iq_len = 0;
    for (i = 0; i < c->nslices; i++)
        free(c->slices[i].data);
    c->nslices = 0;
    c->target = -1;
}

static void ctx_close_socket(BoxContext *c)
{
    if (c->sock >= 0) {
        send_msg(c->sock, MSG_CLOSE, NULL, 0, -1);
        close(c->sock);
        c->sock = -1;
    }
}

static int ctx_open_socket(BoxContext *c)
{
    struct sockaddr_un sa;
    int fd;

    if (c->sock >= 0)
        return 0;
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, BOX_SOCK_PATH, sizeof(sa.sun_path) - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        trace("connect %s failed: %s", BOX_SOCK_PATH, strerror(errno));
        close(fd);
        return -1;
    }
    trace("connect %s ok", BOX_SOCK_PATH);
    c->sock = fd;
    return 0;
}

static void surface_take_frame(BoxSurface *s, int fd,
                               const uint32_t *meta /* fourcc,w,h,ys,uvs,yo,uvo */)
{
    if (s->have_frame && s->fd >= 0)
        close(s->fd);
    /* An answer without a buffer (fd < 0) means the app could not produce
     * the frame.  It still ends the wait, with an error, so the decoder
     * sees a failed picture instead of blocking forever. */
    s->have_frame = 1;
    s->failed = fd < 0;
    s->fd = fd;
    s->fourcc = meta[0];
    s->fwidth = meta[1];
    s->fheight = meta[2];
    s->y_stride = meta[3];
    s->uv_stride = meta[4];
    s->y_off = meta[5];
    s->uv_off = meta[6];
}

static void ctx_map_put(BoxContext *c, uint64_t pts, VASurfaceID surface)
{
    int i, free_slot = -1;
    for (i = 0; i < 64; i++) {
        if (c->map[i].used && c->map[i].pts == pts) {
            c->map[i].surface = surface;
            return;
        }
        if (!c->map[i].used && free_slot < 0)
            free_slot = i;
    }
    if (free_slot < 0) {
        BoxSurface *old = surface_by_id(c->map[0].surface);
        if (old)
            old->failed = 1;
        free_slot = 0;
    }
    c->map[free_slot].used = 1;
    c->map[free_slot].pts = pts;
    c->map[free_slot].surface = surface;
    {
        BoxSurface *s = surface_by_id(surface);
        if (s)
            s->ctx = c->id;
    }
}

static void ctx_map_deliver(BoxContext *c, uint64_t pts, int fd, uint32_t *meta)
{
    int i;
    for (i = 0; i < 64; i++) {
        if (c->map[i].used && c->map[i].pts == pts) {
            BoxSurface *s = surface_by_id(c->map[i].surface);
            c->map[i].used = 0;
            if (s) {
                s->ctx = c->id;
                surface_take_frame(s, fd, meta);
            } else if (fd >= 0) {
                close(fd);
            }
            return;
        }
    }
    if (fd >= 0)
        close(fd);
}

/* read one message from the app, dispatching frames; returns 0 or -1 */
static int ctx_recv_one(BoxContext *c, uint32_t *type, uint8_t **payload,
                        uint32_t *len)
{
    for (;;) {
        int fd = -1;
        uint32_t t, l;
        uint8_t *p = NULL;

        if (recv_hdr(c->sock, &t, &l, &fd))
            return -1;
        if (l) {
            p = malloc(l);
            if (!p) {
                if (fd >= 0)
                    close(fd);
                return -1;
            }
            if (read_full(c->sock, p, l)) {
                free(p);
                if (fd >= 0)
                    close(fd);
                return -1;
            }
        }
        if (t == MSG_FRAME) {
            uint64_t pts = 0;
            uint32_t meta[7];
            if (l >= 8 + 28) {
                memcpy(&pts, p, 8);
                memcpy(meta, p + 8, 28);
                ctx_map_deliver(c, pts, fd, meta);
                fd = -1;
            }
            if (fd >= 0)
                close(fd);
            free(p);
            /* frames and acks can arrive in any order relative to the picture
             * being waited for; hand frames to their surfaces, then return to
             * the caller so it can re-check its state — a delivered frame may
             * satisfy the wait without any further message ever arriving. */
            *type = MSG_FRAME;
            *payload = NULL;
            *len = 0;
            return 0;
        }
        *type = t;
        *payload = p;
        *len = l;
        return 0;
    }
}

static int ctx_wait_ack(BoxContext *c)
{
    uint32_t type, len;
    uint8_t *payload = NULL;

    for (;;) {
        if (ctx_recv_one(c, &type, &payload, &len))
            return -1;
        if (type == MSG_ACK) {
            free(payload);
            return 0;
        }
        free(payload);
        payload = NULL;
    }
}

static int ctx_wait_surface(BoxContext *c, VASurfaceID surface)
{
    uint32_t type, len;
    uint8_t *payload;

    for (;;) {
        BoxSurface *s = surface_by_id(surface);
        if (s && s->have_frame)
            return s->failed ? -1 : 0;
        payload = NULL;
        if (ctx_recv_one(c, &type, &payload, &len))
            return -1;
        free(payload);
    }
}

/* ------------------------------------------------------------------ */
/* helpers                                                            */
/* ------------------------------------------------------------------ */

static int profile_is_h264(VAProfile p)
{
    return p == VAProfileH264Baseline || p == VAProfileH264Main ||
           p == VAProfileH264High || p == VAProfileH264ConstrainedBaseline;
}

static int profile_supported(VAProfile p)
{
    return profile_is_h264(p) || p == VAProfileVP8Version0_3 ||
           p == VAProfileVP9Profile0;
}

/* ------------------------------------------------------------------ */
/* postpone: decode                                                    */
/* ------------------------------------------------------------------ */

static VAStatus box_BeginPicture(VADriverContextP ctx, VAContextID context,
                                 VASurfaceID render_target)
{
    BoxContext *c = ctx_by_id(context);
    (void)ctx;
    if (!c)
        return VA_STATUS_ERROR_INVALID_CONTEXT;
    ctx_reset_picture(c);
    c->target = (int)render_target;
    {
        /* The surface may still carry the frame it held last time it was
         * used; that frame is already exported, so drop it now.  Otherwise
         * vaSyncSurface() would hand the previous picture back. */
        BoxSurface *s = surface_by_id(render_target);
        if (s) {
            if (s->fd >= 0)
                close(s->fd);
            s->fd = -1;
            s->have_frame = 0;
            s->failed = 0;
        }
    }
    return VA_STATUS_SUCCESS;
}

static VAStatus box_RenderPicture(VADriverContextP ctx, VAContextID context,
                                  VABufferID *buffers, int num_buffers)
{
    BoxContext *c = ctx_by_id(context);
    int i, k;
    (void)ctx;

    if (!c)
        return VA_STATUS_ERROR_INVALID_CONTEXT;
    for (k = 0; k < num_buffers; k++) {
        BoxBuffer *b = NULL;
        for (i = 0; i < MAX_BUFFERS; i++) {
            if (g_buffers[i].used && i == (int)buffers[k] - 1) {
                b = &g_buffers[i];
                break;
            }
        }
        if (!b)
            continue;
        switch (b->type) {
        case VAPictureParameterBufferType:
            free(c->pic);
            c->pic = malloc(b->size);
            if (!c->pic)
                return VA_STATUS_ERROR_ALLOCATION_FAILED;
            memcpy(c->pic, b->data, b->size);
            c->pic_len = b->size;
            c->pic_type = b->type;
            break;
        case VAIQMatrixBufferType:
            free(c->iq);
            c->iq = malloc(b->size);
            if (!c->iq)
                return VA_STATUS_ERROR_ALLOCATION_FAILED;
            memcpy(c->iq, b->data, b->size);
            c->iq_len = b->size;
            break;
        case VASliceDataBufferType:
            if (c->nslices >= MAX_SLICES)
                break;
            c->slices[c->nslices].data = malloc(b->size ? b->size : 1);
            if (!c->slices[c->nslices].data)
                return VA_STATUS_ERROR_ALLOCATION_FAILED;
            if (b->size)
                memcpy(c->slices[c->nslices].data, b->data, b->size);
            c->slices[c->nslices].len = b->size;
            c->nslices++;
            break;
        default:
            break;
        }
    }
    return VA_STATUS_SUCCESS;
}

static VAStatus box_EndPicture(VADriverContextP ctx, VAContextID context)
{
    BoxContext *c = ctx_by_id(context);
    Buf b = { 0 };
    uint8_t *extradata = NULL;
    size_t extradata_len = 0;
    uint64_t pts;
    int i, r;
    (void)ctx;

    if (!c)
        return VA_STATUS_ERROR_INVALID_CONTEXT;
    if (c->sock < 0 && ctx_open_socket(c)) {
        trace("EndPicture: no socket, picture %llu dropped", (unsigned long long)c->next_pts);
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }

    if (!c->have_extradata && profile_is_h264(c->profile) && c->pic &&
        c->pic_len >= sizeof(VAPictureParameterBufferH264)) {
        extradata = h264_build_extradata(
            (const VAPictureParameterBufferH264 *)c->pic, &extradata_len);
        c->have_extradata = 1;
    }

    pts = c->next_pts++;
    trace("EndPicture: pts=%llu profile=%d %dx%d slices=%d extradata=%zu",
          (unsigned long long)pts, c->profile, c->width, c->height,
          c->nslices, extradata_len);
    buf_u32(&b, (uint32_t)c->profile);
    buf_u32(&b, (uint32_t)c->width);
    buf_u32(&b, (uint32_t)c->height);
    buf_u64(&b, pts);
    buf_u32(&b, (uint32_t)extradata_len);
    if (extradata_len)
        buf_bytes(&b, extradata, extradata_len);
    buf_u32(&b, (uint32_t)c->nslices);
    for (i = 0; i < c->nslices; i++) {
        if (profile_is_h264(c->profile)) {
            static const uint8_t sc[4] = { 0, 0, 0, 1 };
            buf_bytes(&b, sc, 4);
        }
        buf_u32(&b, c->slices[i].len);
        buf_bytes(&b, c->slices[i].data, c->slices[i].len);
    }
    free(extradata);

    ctx_map_put(c, pts, (VASurfaceID)c->target);
    r = send_msg(c->sock, MSG_DECODE, b.p, (uint32_t)b.len, -1);
    free(b.p);
    if (r || ctx_wait_ack(c)) {
        trace("EndPicture: send/ack failed (send=%d), dropping context socket", r);
        ctx_close_socket(c);
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    trace("EndPicture: acked pts=%llu", (unsigned long long)pts);
    ctx_reset_picture(c);
    return VA_STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* config / context / buffer / surface                                 */
/* ------------------------------------------------------------------ */

static VAStatus box_QueryConfigProfiles(VADriverContextP ctx, VAProfile *list,
                                        int *num)
{
    int n = 0;
    (void)ctx;
    list[n++] = VAProfileH264Baseline;
    list[n++] = VAProfileH264Main;
    list[n++] = VAProfileH264High;
    list[n++] = VAProfileH264ConstrainedBaseline;
    list[n++] = VAProfileVP8Version0_3;
    list[n++] = VAProfileVP9Profile0;
    *num = n;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_QueryConfigEntrypoints(VADriverContextP ctx,
                                           VAProfile profile,
                                           VAEntrypoint *list, int *num)
{
    (void)ctx;
    if (!profile_supported(profile))
        return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
    list[0] = VAEntrypointVLD;
    *num = 1;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_GetConfigAttributes(VADriverContextP ctx, VAProfile profile,
                                        VAEntrypoint entrypoint,
                                        VAConfigAttrib *attribs, int num)
{
    int i;
    (void)ctx;
    if (!profile_supported(profile))
        return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
    if (entrypoint != VAEntrypointVLD)
        return VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
    for (i = 0; i < num; i++) {
        if (attribs[i].type == VAConfigAttribRTFormat)
            attribs[i].value = VA_RT_FORMAT_YUV420;
        else
            attribs[i].value = VA_ATTRIB_NOT_SUPPORTED;
    }
    return VA_STATUS_SUCCESS;
}

static VAStatus box_CreateConfig(VADriverContextP ctx, VAProfile profile,
                                 VAEntrypoint entrypoint,
                                 VAConfigAttrib *attribs, int num,
                                 VAConfigID *config_id)
{
    int i, slot = -1;
    (void)ctx;
    trace("CreateConfig: profile=%d entrypoint=%d", profile, entrypoint);
    if (!profile_supported(profile))
        return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
    if (entrypoint != VAEntrypointVLD)
        return VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
    for (i = 0; i < MAX_CONFIGS; i++) {
        if (!g_configs[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return VA_STATUS_ERROR_OPERATION_FAILED;
    g_configs[slot].used = 1;
    g_configs[slot].profile = profile;
    g_configs[slot].entrypoint = entrypoint;
    g_configs[slot].rt_format = VA_RT_FORMAT_YUV420;
    for (i = 0; i < num; i++) {
        if (attribs[i].type == VAConfigAttribRTFormat &&
            attribs[i].value != VA_ATTRIB_NOT_SUPPORTED)
            g_configs[slot].rt_format = (int)attribs[i].value;
    }
    *config_id = (VAConfigID)(slot + 1);
    return VA_STATUS_SUCCESS;
}

static VAStatus box_DestroyConfig(VADriverContextP ctx, VAConfigID config_id)
{
    (void)ctx;
    if (config_id < 1 || config_id > MAX_CONFIGS)
        return VA_STATUS_ERROR_INVALID_CONFIG;
    g_configs[config_id - 1].used = 0;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_QueryConfigAttributes(VADriverContextP ctx,
                                          VAConfigID config_id,
                                          VAProfile *profile,
                                          VAEntrypoint *entrypoint,
                                          VAConfigAttrib *attribs, int *num)
{
    (void)ctx;
    if (config_id < 1 || config_id > MAX_CONFIGS || !g_configs[config_id - 1].used)
        return VA_STATUS_ERROR_INVALID_CONFIG;
    *profile = g_configs[config_id - 1].profile;
    *entrypoint = g_configs[config_id - 1].entrypoint;
    if (*num > 0) {
        attribs[0].type = VAConfigAttribRTFormat;
        attribs[0].value = (unsigned)g_configs[config_id - 1].rt_format;
        *num = 1;
    }
    return VA_STATUS_SUCCESS;
}

static VAStatus box_CreateSurfaces2(VADriverContextP ctx, unsigned format,
                                    unsigned width, unsigned height,
                                    VASurfaceID *surfaces, unsigned num,
                                    VASurfaceAttrib *attribs,
                                    unsigned num_attribs)
{
    unsigned i;
    (void)ctx;
    (void)attribs;
    (void)num_attribs;
    if (!(format & VA_RT_FORMAT_YUV420))
        return VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
    for (i = 0; i < num; i++) {
        int slot;
        for (slot = 0; slot < MAX_SURFACES; slot++)
            if (!g_surfaces[slot].used)
                break;
        if (slot == MAX_SURFACES)
            return VA_STATUS_ERROR_OPERATION_FAILED;
        memset(&g_surfaces[slot], 0, sizeof(g_surfaces[slot]));
        g_surfaces[slot].used = 1;
        g_surfaces[slot].width = (int)width;
        g_surfaces[slot].height = (int)height;
        g_surfaces[slot].format = (int)format;
        g_surfaces[slot].fd = -1;
        surfaces[i] = (VASurfaceID)slot;
    }
    return VA_STATUS_SUCCESS;
}

static VAStatus box_CreateSurfaces(VADriverContextP ctx, int width, int height,
                                   int format, int num_surfaces,
                                   VASurfaceID *surfaces)
{
    return box_CreateSurfaces2(ctx, (unsigned)format, (unsigned)width,
                               (unsigned)height, surfaces,
                               (unsigned)num_surfaces, NULL, 0);
}

static VAStatus box_DestroySurfaces(VADriverContextP ctx, VASurfaceID *surfaces,
                                    int num)
{
    int i;
    (void)ctx;
    for (i = 0; i < num; i++) {
        BoxSurface *s = surface_by_id(surfaces[i]);
        if (!s)
            continue;
        if (s->fd >= 0)
            close(s->fd);
        memset(s, 0, sizeof(*s));
    }
    return VA_STATUS_SUCCESS;
}

static VAStatus box_QuerySurfaceAttributes(VADriverContextP ctx,
                                           VAConfigID config_id,
                                           VASurfaceAttrib *attribs,
                                           unsigned int *num)
{
    (void)ctx;
    (void)config_id;
    if (!attribs) {
        *num = 5;
        return VA_STATUS_SUCCESS;
    }
    if (*num < 5) {
        *num = 5;
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    attribs[0].type = VASurfaceAttribPixelFormat;
    attribs[0].flags = VA_SURFACE_ATTRIB_GETTABLE;
    attribs[0].value.type = VAGenericValueTypeInteger;
    attribs[0].value.value.i = VA_FOURCC_NV12;
    attribs[1].type = VASurfaceAttribMinWidth;
    attribs[1].flags = VA_SURFACE_ATTRIB_GETTABLE;
    attribs[1].value.type = VAGenericValueTypeInteger;
    attribs[1].value.value.i = 16;
    attribs[2].type = VASurfaceAttribMaxWidth;
    attribs[2].flags = VA_SURFACE_ATTRIB_GETTABLE;
    attribs[2].value.type = VAGenericValueTypeInteger;
    attribs[2].value.value.i = 8192;
    attribs[3].type = VASurfaceAttribMinHeight;
    attribs[3].flags = VA_SURFACE_ATTRIB_GETTABLE;
    attribs[3].value.type = VAGenericValueTypeInteger;
    attribs[3].value.value.i = 16;
    attribs[4].type = VASurfaceAttribMaxHeight;
    attribs[4].flags = VA_SURFACE_ATTRIB_GETTABLE;
    attribs[4].value.type = VAGenericValueTypeInteger;
    attribs[4].value.value.i = 8192;
    *num = 5;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_CreateContext(VADriverContextP ctx, VAConfigID config_id,
                                  int picture_width, int picture_height,
                                  int flag, VASurfaceID *render_targets,
                                  int num_render_targets, VAContextID *context)
{
    int i, slot = -1;
    (void)ctx;
    (void)flag;
    (void)render_targets;
    (void)num_render_targets;
    if (config_id < 1 || config_id > MAX_CONFIGS || !g_configs[config_id - 1].used)
        return VA_STATUS_ERROR_INVALID_CONFIG;
    for (i = 0; i < MAX_CONTEXTS; i++) {
        if (!g_contexts[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return VA_STATUS_ERROR_OPERATION_FAILED;
    memset(&g_contexts[slot], 0, sizeof(g_contexts[slot]));
    g_contexts[slot].used = 1;
    g_contexts[slot].id = (VAContextID)(slot + 1);
    g_contexts[slot].config = config_id;
    g_contexts[slot].profile = g_configs[config_id - 1].profile;
    g_contexts[slot].width = picture_width;
    g_contexts[slot].height = picture_height;
    g_contexts[slot].sock = -1;
    g_contexts[slot].target = -1;
    *context = g_contexts[slot].id;
    trace("CreateContext: ctx=%d profile=%d %dx%d", (int)g_contexts[slot].id,
          g_contexts[slot].profile, picture_width, picture_height);
    return VA_STATUS_SUCCESS;
}

static VAStatus box_DestroyContext(VADriverContextP ctx, VAContextID context)
{
    BoxContext *c = ctx_by_id(context);
    (void)ctx;
    if (!c)
        return VA_STATUS_ERROR_INVALID_CONTEXT;
    ctx_close_socket(c);
    ctx_reset_picture(c);
    memset(c, 0, sizeof(*c));
    return VA_STATUS_SUCCESS;
}

static VAStatus box_CreateBuffer(VADriverContextP ctx, VAContextID context,
                                 VABufferType type, unsigned int size,
                                 unsigned int num_elements, void *data,
                                 VABufferID *buf_id)
{
    int i, slot = -1;
    (void)ctx;
    for (i = 0; i < MAX_BUFFERS; i++) {
        if (!g_buffers[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return VA_STATUS_ERROR_OPERATION_FAILED;
    g_buffers[slot].used = 1;
    g_buffers[slot].type = type;
    g_buffers[slot].size = size;
    g_buffers[slot].num_elements = num_elements;
    g_buffers[slot].context = context;
    g_buffers[slot].data = malloc(size ? size : 1);
    if (!g_buffers[slot].data)
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    if (data && size)
        memcpy(g_buffers[slot].data, data, size);
    *buf_id = (VABufferID)(slot + 1);
    return VA_STATUS_SUCCESS;
}

static VAStatus box_BufferSetNumElements(VADriverContextP ctx, VABufferID id,
                                         unsigned int num_elements)
{
    (void)ctx;
    if (id < 1 || id > MAX_BUFFERS || !g_buffers[id - 1].used)
        return VA_STATUS_ERROR_INVALID_BUFFER;
    g_buffers[id - 1].num_elements = num_elements;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_MapBuffer(VADriverContextP ctx, VABufferID id, void **pbuf)
{
    (void)ctx;
    if (id < 1 || id > MAX_BUFFERS || !g_buffers[id - 1].used)
        return VA_STATUS_ERROR_INVALID_BUFFER;
    *pbuf = g_buffers[id - 1].data;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_MapBuffer2(VADriverContextP ctx, VABufferID id, void **pbuf,
                               uint32_t flags)
{
    (void)flags;
    return box_MapBuffer(ctx, id, pbuf);
}

static VAStatus box_UnmapBuffer(VADriverContextP ctx, VABufferID id)
{
    (void)ctx;
    (void)id;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_DestroyBuffer(VADriverContextP ctx, VABufferID id)
{
    (void)ctx;
    if (id < 1 || id > MAX_BUFFERS || !g_buffers[id - 1].used)
        return VA_STATUS_ERROR_INVALID_BUFFER;
    free(g_buffers[id - 1].data);
    memset(&g_buffers[id - 1], 0, sizeof(g_buffers[id - 1]));
    return VA_STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* sync / export                                                       */
/* ------------------------------------------------------------------ */

static VAStatus box_SyncSurface(VADriverContextP ctx, VASurfaceID surface)
{
    BoxSurface *s = surface_by_id(surface);
    BoxContext *c;
    (void)ctx;

    if (!s)
        return VA_STATUS_ERROR_INVALID_SURFACE;
    if (s->have_frame) {
        int failed = s->failed;
        s->failed = 0;
        return failed ? VA_STATUS_ERROR_OPERATION_FAILED : VA_STATUS_SUCCESS;
    }
    c = ctx_by_id(s->ctx);
    if (!c || c->sock < 0) {
        trace("SyncSurface: surface %d ctx=%d sock missing", surface, s->ctx);
        return VA_STATUS_ERROR_INVALID_CONTEXT;
    }
    if (ctx_wait_surface(c, surface)) {
        trace("SyncSurface: wait failed for surface %d", surface);
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    s->failed = 0;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_SyncSurface2(VADriverContextP ctx, VASurfaceID surface,
                                 uint64_t timeout_ns)
{
    (void)timeout_ns;
    return box_SyncSurface(ctx, surface);
}

static VAStatus box_SyncBuffer(VADriverContextP ctx, VABufferID id,
                               uint64_t timeout_ns)
{
    (void)ctx;
    (void)id;
    (void)timeout_ns;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_QuerySurfaceStatus(VADriverContextP ctx,
                                       VASurfaceID surface,
                                       VASurfaceStatus *status)
{
    BoxSurface *s = surface_by_id(surface);
    (void)ctx;
    if (!s)
        return VA_STATUS_ERROR_INVALID_SURFACE;
    *status = s->have_frame ? VASurfaceReady : VASurfaceRendering;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_ExportSurfaceHandle(VADriverContextP ctx,
                                        VASurfaceID surface_id,
                                        uint32_t mem_type, uint32_t flags,
                                        void *descriptor)
{
    BoxSurface *s;
    VADRMPRIMESurfaceDescriptor *d = descriptor;
    int fd;
    (void)ctx;
    (void)flags;

    if (mem_type != VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2)
        return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
    s = surface_by_id(surface_id);
    if (!s || !s->have_frame || s->fd < 0) {
        trace("ExportSurface: surface %d not ready (s=%p have=%d fd=%d)",
              surface_id, (void *)s, s ? s->have_frame : -1, s ? s->fd : -1);
        return VA_STATUS_ERROR_INVALID_SURFACE;
    }
    fd = dup(s->fd);
    if (fd < 0)
        return VA_STATUS_ERROR_OPERATION_FAILED;
    trace("ExportSurface: surface %d fd=%d %dx%d", surface_id, fd,
          s->fwidth, s->fheight);

    memset(d, 0, sizeof(*d));
    d->fourcc = VA_FOURCC_NV12;
    d->width = s->fwidth;
    d->height = s->fheight;
    d->num_objects = 1;
    d->objects[0].fd = fd;
    d->objects[0].size = s->y_stride * s->fheight +
                         s->uv_stride * ((s->fheight + 1) / 2);
    d->objects[0].drm_format_modifier = 0; /* linear dma-heap buffer */
    d->num_layers = 2;
    d->layers[0].drm_format = DRM_FORMAT_R8;
    d->layers[0].num_planes = 1;
    d->layers[0].object_index[0] = 0;
    d->layers[0].offset[0] = s->y_off;
    d->layers[0].pitch[0] = s->y_stride;
    d->layers[1].drm_format = DRM_FORMAT_GR88;
    d->layers[1].num_planes = 1;
    d->layers[1].object_index[0] = 0;
    d->layers[1].offset[0] = s->uv_off;
    d->layers[1].pitch[0] = s->uv_stride;
    return VA_STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* unimplemented surface/image/display plumbing                        */
/* ------------------------------------------------------------------ */

static VAStatus box_QueryImageFormats(VADriverContextP ctx, VAImageFormat *list,
                                      int *num)
{
    (void)ctx;
    (void)list;
    *num = 0;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_CreateImage(VADriverContextP ctx, VAImageFormat *format,
                                int width, int height, VAImage *image)
{
    (void)ctx;
    (void)format;
    (void)width;
    (void)height;
    (void)image;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus box_DeriveImage(VADriverContextP ctx, VASurfaceID surface,
                                VAImage *image)
{
    (void)ctx;
    (void)surface;
    (void)image;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus box_DestroyImage(VADriverContextP ctx, VAImageID image)
{
    (void)ctx;
    (void)image;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_SetImagePalette(VADriverContextP ctx, VAImageID image,
                                    unsigned char *palette)
{
    (void)ctx;
    (void)image;
    (void)palette;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus box_GetImage(VADriverContextP ctx, VASurfaceID surface, int x,
                             int y, unsigned w, unsigned h, VAImageID image)
{
    (void)ctx;
    (void)surface;
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)image;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus box_PutImage(VADriverContextP ctx, VASurfaceID surface,
                             VAImageID image, int sx, int sy, unsigned sw,
                             unsigned sh, int dx, int dy, unsigned dw,
                             unsigned dh)
{
    (void)ctx;
    (void)surface;
    (void)image;
    (void)sx;
    (void)sy;
    (void)sw;
    (void)sh;
    (void)dx;
    (void)dy;
    (void)dw;
    (void)dh;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus box_QuerySubpictureFormats(VADriverContextP ctx,
                                           VAImageFormat *list,
                                           unsigned int *flags, unsigned *num)
{
    (void)ctx;
    (void)list;
    (void)flags;
    *num = 0;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_CreateSubpicture(VADriverContextP ctx, VAImageID image,
                                     VASubpictureID *subpicture)
{
    (void)ctx;
    (void)image;
    (void)subpicture;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus box_DestroySubpicture(VADriverContextP ctx,
                                      VASubpictureID subpicture)
{
    (void)ctx;
    (void)subpicture;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_SetSubpictureImage(VADriverContextP ctx,
                                       VASubpictureID subpicture,
                                       VAImageID image)
{
    (void)ctx;
    (void)subpicture;
    (void)image;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus box_SetSubpictureChromakey(VADriverContextP ctx,
                                           VASubpictureID subpicture,
                                           unsigned int min, unsigned int max,
                                           unsigned int mask)
{
    (void)ctx;
    (void)subpicture;
    (void)min;
    (void)max;
    (void)mask;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus box_SetSubpictureGlobalAlpha(VADriverContextP ctx,
                                             VASubpictureID subpicture,
                                             float alpha)
{
    (void)ctx;
    (void)subpicture;
    (void)alpha;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus box_AssociateSubpicture(VADriverContextP ctx,
                                        VASubpictureID subpicture,
                                        VASurfaceID *targets, int num,
                                        short sx, short sy, unsigned short sw,
                                        unsigned short sh, short dx, short dy,
                                        unsigned short dw, unsigned short dh,
                                        unsigned int flags)
{
    (void)ctx;
    (void)subpicture;
    (void)targets;
    (void)num;
    (void)sx;
    (void)sy;
    (void)sw;
    (void)sh;
    (void)dx;
    (void)dy;
    (void)dw;
    (void)dh;
    (void)flags;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus box_DeassociateSubpicture(VADriverContextP ctx,
                                          VASubpictureID subpicture,
                                          VASurfaceID *targets, int num)
{
    (void)ctx;
    (void)subpicture;
    (void)targets;
    (void)num;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_QueryDisplayAttributes(VADriverContextP ctx,
                                           VADisplayAttribute *list,
                                           int *num)
{
    (void)ctx;
    (void)list;
    *num = 0;
    return VA_STATUS_SUCCESS;
}

static VAStatus box_GetDisplayAttributes(VADriverContextP ctx,
                                         VADisplayAttribute *list, int num)
{
    (void)ctx;
    (void)list;
    (void)num;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus box_SetDisplayAttributes(VADriverContextP ctx,
                                         VADisplayAttribute *list, int num)
{
    (void)ctx;
    (void)list;
    (void)num;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus box_Terminate(VADriverContextP ctx)
{
    int i;
    (void)ctx;
    for (i = 0; i < MAX_CONTEXTS; i++) {
        if (g_contexts[i].used) {
            ctx_close_socket(&g_contexts[i]);
            ctx_reset_picture(&g_contexts[i]);
        }
    }
    for (i = 0; i < MAX_BUFFERS; i++)
        free(g_buffers[i].data);
    for (i = 0; i < MAX_SURFACES; i++)
        if (g_surfaces[i].used && g_surfaces[i].fd >= 0)
            close(g_surfaces[i].fd);
    memset(g_contexts, 0, sizeof(g_contexts));
    memset(g_buffers, 0, sizeof(g_buffers));
    memset(g_surfaces, 0, sizeof(g_surfaces));
    memset(g_configs, 0, sizeof(g_configs));
    g_terminated = 1;
    return VA_STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* driver entry point                                                  */
/* ------------------------------------------------------------------ */

static VAStatus box_init(VADriverContextP ctx)
{
    struct VADriverVTable *vt = ctx->vtable;

    trace("box_init: driver loaded");
    if (!vt)
        return VA_STATUS_ERROR_INVALID_CONTEXT;
    ctx->max_profiles = 8;
    ctx->max_entrypoints = 2;
    ctx->max_attributes = 4;
    ctx->max_image_formats = 2;
    ctx->max_subpic_formats = 2;
    ctx->max_display_attributes = 2;
    ctx->str_vendor = "Box MediaCodec bridge";

    vt->vaTerminate = box_Terminate;
    vt->vaQueryConfigProfiles = box_QueryConfigProfiles;
    vt->vaQueryConfigEntrypoints = box_QueryConfigEntrypoints;
    vt->vaGetConfigAttributes = box_GetConfigAttributes;
    vt->vaCreateConfig = box_CreateConfig;
    vt->vaDestroyConfig = box_DestroyConfig;
    vt->vaQueryConfigAttributes = box_QueryConfigAttributes;
    vt->vaCreateSurfaces = box_CreateSurfaces;
    vt->vaCreateSurfaces2 = box_CreateSurfaces2;
    vt->vaDestroySurfaces = box_DestroySurfaces;
    vt->vaQuerySurfaceAttributes = box_QuerySurfaceAttributes;
    vt->vaCreateContext = box_CreateContext;
    vt->vaDestroyContext = box_DestroyContext;
    vt->vaCreateBuffer = box_CreateBuffer;
    vt->vaCreateBuffer2 = NULL;
    vt->vaBufferSetNumElements = box_BufferSetNumElements;
    vt->vaMapBuffer = box_MapBuffer;
    vt->vaMapBuffer2 = box_MapBuffer2;
    vt->vaUnmapBuffer = box_UnmapBuffer;
    vt->vaDestroyBuffer = box_DestroyBuffer;
    vt->vaBeginPicture = box_BeginPicture;
    vt->vaRenderPicture = box_RenderPicture;
    vt->vaEndPicture = box_EndPicture;
    vt->vaSyncSurface = box_SyncSurface;
    vt->vaSyncSurface2 = box_SyncSurface2;
    vt->vaSyncBuffer = box_SyncBuffer;
    vt->vaQuerySurfaceStatus = box_QuerySurfaceStatus;
    vt->vaExportSurfaceHandle = box_ExportSurfaceHandle;
    vt->vaQueryImageFormats = box_QueryImageFormats;
    vt->vaCreateImage = box_CreateImage;
    vt->vaDeriveImage = box_DeriveImage;
    vt->vaDestroyImage = box_DestroyImage;
    vt->vaSetImagePalette = box_SetImagePalette;
    vt->vaGetImage = box_GetImage;
    vt->vaPutImage = box_PutImage;
    vt->vaQuerySubpictureFormats = box_QuerySubpictureFormats;
    vt->vaCreateSubpicture = box_CreateSubpicture;
    vt->vaDestroySubpicture = box_DestroySubpicture;
    vt->vaSetSubpictureImage = box_SetSubpictureImage;
    vt->vaSetSubpictureChromakey = box_SetSubpictureChromakey;
    vt->vaSetSubpictureGlobalAlpha = box_SetSubpictureGlobalAlpha;
    vt->vaAssociateSubpicture = box_AssociateSubpicture;
    vt->vaDeassociateSubpicture = box_DeassociateSubpicture;
    vt->vaQueryDisplayAttributes = box_QueryDisplayAttributes;
    vt->vaGetDisplayAttributes = box_GetDisplayAttributes;
    vt->vaSetDisplayAttributes = box_SetDisplayAttributes;
    return VA_STATUS_SUCCESS;
}

VAStatus __vaDriverInit_1_25(VADriverContextP ctx)
{
    return box_init(ctx);
}

VAStatus __vaDriverInit_1_0(VADriverContextP ctx)
{
    return box_init(ctx);
}

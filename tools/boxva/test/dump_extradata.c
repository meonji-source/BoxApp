/*
 * Offline check for boxva's H.264 parameter set reconstruction.
 *
 * Loads the real driver, walks a picture through it against a stub of the
 * app side, and writes the csd blob it produced.  Build and run inside
 * Alpine, then parse the blob with the spec in hand (or ffprobe).
 */
#include <va/va.h>
#include <va/va_backend.h>

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define SOCK_PATH "/tmp/box-media.sock"

VAStatus __vaDriverInit_1_25(struct VADriverContext *ctx);

static int listen_fd;
static uint64_t got_pts;

static int read_full(int fd, void *buf, size_t len)
{
    char *p = buf;
    while (len) {
        ssize_t n = read(fd, p, len);
        if (n <= 0)
            return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int write_full(int fd, const void *buf, size_t len)
{
    const char *p = buf;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n <= 0)
            return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static void *server_main(void *arg)
{
    uint32_t hdr[2];
    uint8_t *payload;
    uint32_t edlen, profile, w, h;
    uint64_t pts;
    FILE *f;
    int c;

    (void)arg;
    c = accept(listen_fd, NULL, NULL);
    if (c < 0)
        return NULL;
    if (read_full(c, hdr, sizeof(hdr)))
        return NULL;
    printf("message type %u, %u bytes\n", hdr[0], hdr[1]);
    payload = malloc(hdr[1]);
    if (read_full(c, payload, hdr[1]))
        return NULL;
    memcpy(&profile, payload, 4);
    memcpy(&w, payload + 4, 4);
    memcpy(&h, payload + 8, 4);
    memcpy(&pts, payload + 12, 8);
    memcpy(&edlen, payload + 20, 4);
    got_pts = pts;
    printf("profile %u (%s), coded %ux%u, pts %llu, extradata %u bytes\n",
           profile,
           profile == 6 ? "main" : profile == 7 ? "high" : profile == 5 ? "baseline" : "?",
           w, h, (unsigned long long)pts, edlen);
    if (edlen > 8 && edlen < hdr[1]) {
        f = fopen("/tmp/extradata.h264", "wb");
        fwrite(payload + 24, 1, edlen, f);
        fclose(f);
    }
    {
        uint32_t ack[2] = { 2, 0 };
        write_full(c, ack, sizeof(ack));
    }
    /* answer the frame the main thread is about to wait for, without a buffer */
    {
        struct {
            uint32_t hdr[2];
            uint8_t frame[36];
        } m;
        memset(&m, 0, sizeof(m));
        m.hdr[0] = 3;
        m.hdr[1] = sizeof(m.frame);
        memcpy(m.frame, &got_pts, 8);
        write_full(c, &m, sizeof(m));
    }
    sleep(1);
    close(c);
    return NULL;
}

int main(void)
{
    struct VADriverContext *ctx = calloc(1, sizeof(*ctx));
    struct VADriverVTable *vt;
    VAStatus st;
    VAConfigID cfg;
    VAContextID vctx;
    VASurfaceID surf;
    VABufferID bufs[2];
    VAPictureParameterBufferH264 pic;
    uint8_t slice[8] = { 0x65, 0x88, 0x84, 0x21, 0xff, 0x00, 0x11, 0x22 };
    struct sockaddr_un sa;
    pthread_t th;

    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strcpy(sa.sun_path, SOCK_PATH);
    unlink(SOCK_PATH);
    listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (bind(listen_fd, (struct sockaddr *)&sa, sizeof(sa)) || listen(listen_fd, 1)) {
        perror("bind/listen");
        return 1;
    }
    pthread_create(&th, NULL, server_main, NULL);

    ctx->vtable = calloc(1, sizeof(*ctx->vtable));
    st = __vaDriverInit_1_25(ctx);
    if (st != VA_STATUS_SUCCESS) {
        printf("driver init failed: %d\n", st);
        return 1;
    }
    vt = ctx->vtable;
    printf("vendor: %s\n", ctx->str_vendor);

    st = vt->vaCreateConfig(ctx, VAProfileH264High, VAEntrypointVLD, NULL, 0, &cfg);
    printf("create config: %d\n", st);
    st = vt->vaCreateSurfaces(ctx, 1920, 1088, VA_RT_FORMAT_YUV420, 1, &surf);
    printf("create surfaces: %d (surface %u)\n", st, surf);
    st = vt->vaCreateContext(ctx, cfg, 1920, 1088, 0, &surf, 1, &vctx);
    printf("create context: %d\n", st);

    memset(&pic, 0, sizeof(pic));
    pic.picture_width_in_mbs_minus1 = 119;    /* 1920 */
    pic.picture_height_in_mbs_minus1 = 67;    /* 1088 */
    pic.num_ref_frames = 4;
    pic.seq_fields.bits.chroma_format_idc = 1;
    pic.seq_fields.bits.frame_mbs_only_flag = 1;
    pic.seq_fields.bits.direct_8x8_inference_flag = 1;
    pic.seq_fields.bits.log2_max_frame_num_minus4 = 0;
    pic.seq_fields.bits.pic_order_cnt_type = 0;
    pic.seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4 = 2;
    pic.pic_fields.bits.entropy_coding_mode_flag = 1;
    pic.pic_fields.bits.weighted_bipred_idc = 1;
    pic.pic_fields.bits.deblocking_filter_control_present_flag = 1;
    pic.pic_fields.bits.reference_pic_flag = 1;
    pic.chroma_qp_index_offset = 0;
    pic.second_chroma_qp_index_offset = 0;
    if (getenv("BOXVA_P8X8"))
        pic.pic_fields.bits.transform_8x8_mode_flag = 1;
    if (getenv("BOXVA_POC"))
        pic.seq_fields.bits.pic_order_cnt_type = atoi(getenv("BOXVA_POC"));
    if (getenv("BOXVA_DEPTH"))
        pic.bit_depth_luma_minus8 = pic.bit_depth_chroma_minus8 = 2;

    st = vt->vaCreateBuffer(ctx, vctx, VAPictureParameterBufferType,
                            sizeof(pic), 1, &pic, &bufs[0]);
    printf("pic buffer: %d\n", st);
    st = vt->vaCreateBuffer(ctx, vctx, VASliceDataBufferType, sizeof(slice), 1,
                            slice, &bufs[1]);
    printf("slice buffer: %d\n", st);

    st = vt->vaBeginPicture(ctx, vctx, surf);
    printf("begin: %d\n", st);
    st = vt->vaRenderPicture(ctx, vctx, bufs, 2);
    printf("render: %d\n", st);
    st = vt->vaEndPicture(ctx, vctx);
    printf("end: %d\n", st);
    st = vt->vaSyncSurface(ctx, surf);
    printf("sync (expect an error: the stub sends no buffer): %d\n", st);
    pthread_join(th, NULL);
    return 0;
}

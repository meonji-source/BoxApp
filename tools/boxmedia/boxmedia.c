/*
 * boxmedia.c - MediaCodec side of the guest VA-API bridge
 *
 * The guest's box_drv_video.so connects to <rootfs>/tmp/box-media.sock and
 * forwards H.264/VP8/VP9 pictures.  This side decodes them with AMediaCodec,
 * renders into an ImageReader, copies the NV12 planes into a linear dma-heap
 * buffer and hands the fd back over the same socket.  The guest imports that
 * fd as a dmabuf with EGL, so no frame ever goes through the CPU twice and no
 * gralloc modifier surprises can appear: dma-heap buffers are plain linear.
 */

#include <android/log.h>
#include <jni.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <linux/dma-heap.h>

#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#define LOG_TAG "boxmedia"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

#define MSG_DECODE 1
#define MSG_ACK    2
#define MSG_FRAME  3
#define MSG_EOS    4
#define MSG_CLOSE  5

#define DRM_FORMAT_NV12 0x3231564e

/* must match VA profile numbers in va.h */
#define PROFILE_H264_BASELINE 5
#define PROFILE_H264_MAIN     6
#define PROFILE_H264_HIGH     7
#define PROFILE_H264_CBASELINE 13
#define PROFILE_VP8           14
#define PROFILE_VP9_0         19

typedef struct {
    uint32_t type;
    uint32_t len;
} MsgHdr;

typedef struct {
    uint64_t pts;
    uint32_t fourcc;
    uint32_t width;
    uint32_t height;
    uint32_t y_stride;
    uint32_t uv_stride;
    uint32_t y_off;
    uint32_t uv_off;
} FrameMsg;

static JavaVM *g_vm;
static int g_listen_fd = -1;
static pthread_t g_listen_thread;
static volatile int g_stop;

/* ------------------------------------------------------------------ */
/* socket helper                                                       */
/* ------------------------------------------------------------------ */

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
        pass_fd = -1;
    }
    if (len)
        return write_full(fd, payload, len);
    return 0;
}

/* ------------------------------------------------------------------ */
/* dma-heap                                                            */
/* ------------------------------------------------------------------ */

static int dmabuf_alloc(size_t len)
{
    static const char *heaps[] = {
        "/dev/dma_heap/system-uncached",
        "/dev/dma_heap/system",
    };
    size_t i;

    for (i = 0; i < sizeof(heaps) / sizeof(heaps[0]); i++) {
        int heap = open(heaps[i], O_RDONLY | O_CLOEXEC);
        struct dma_heap_allocation_data data;
        int r;

        if (heap < 0)
            continue;
        memset(&data, 0, sizeof(data));
        data.len = (uint64_t)len;
        data.fd_flags = O_RDWR | O_CLOEXEC;
        data.heap_flags = 0;
        r = ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &data);
        close(heap);
        if (r == 0)
            return (int)data.fd;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* session                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    int fd;
    pthread_t th_dummy;
    AMediaCodec *codec;
    jobject reader;
    jobject surface;
    ANativeWindow *window;
    int width;
    int height;
    int y_stride;
    int uv_stride;
    int uv_off;
    int configured;
    int failed;
    int64_t fed;
} Session;

static const char *mime_from_profile(int profile)
{
    switch (profile) {
    case PROFILE_H264_BASELINE:
    case PROFILE_H264_MAIN:
    case PROFILE_H264_HIGH:
    case PROFILE_H264_CBASELINE:
        return "video/avc";
    case PROFILE_VP8:
        return "video/x-vnd.on2.vp8";
    case PROFILE_VP9_0:
        return "video/x-vnd.on2.vp9";
    default:
        return NULL;
    }
}

/* H.264 slices travel with their AnnexB start code on the wire; the other
 * codecs do not.  The slice parser below has to account for those 4 bytes. */
static int profile_is_h264(int profile)
{
    return profile == PROFILE_H264_BASELINE || profile == PROFILE_H264_MAIN ||
           profile == PROFILE_H264_HIGH || profile == PROFILE_H264_CBASELINE;
}

static void session_send_frame(Session *s, JNIEnv *env, uint64_t pts)
{
    FrameMsg m;
    jobject image = NULL;
    int fd = -1;
    void *map = MAP_FAILED;
    size_t len = 0;
    int sent = 0;

    memset(&m, 0, sizeof(m));
    m.pts = pts;
    if (s->fd < 0)
        return;
    if (s->failed) {
        send_msg(s->fd, MSG_FRAME, &m, sizeof(m), -1);
        return;
    }

    (*env)->PushLocalFrame(env, 32);
    {
        jclass irCls = (*env)->GetObjectClass(env, s->reader);
        jmethodID mid = (*env)->GetMethodID(env, irCls, "acquireNextImage",
                                            "()Landroid/media/Image;");
        int tries;

        /* Frames leave the codec in display order, so the queue of rendered
         * images matches the order of releaseOutputBuffer() calls.  Taking
         * them strictly first-in first-out keeps every image with the
         * timestamp it was rendered for; acquireLatestImage() drops images
         * and would shift the stream against the guest's timestamps. */
        for (tries = 0; tries < 2000 && !image; tries++) {
            image = (*env)->CallObjectMethod(env, s->reader, mid);
            if ((*env)->ExceptionCheck(env)) {
                (*env)->ExceptionClear(env);
                break;
            }
            if (!image)
                usleep(1000);
        }
    }
    if (!image) {
        LOGW("no image for pts %llu", (unsigned long long)pts);
        goto done;
    }

    len = (size_t)s->y_stride * (size_t)s->height +
          (size_t)s->uv_stride * (size_t)((s->height + 1) / 2);
    fd = dmabuf_alloc(len);
    if (fd < 0) {
        LOGE("dma-heap allocation of %zu bytes failed", len);
        goto done;
    }
    map = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        LOGE("mmap of dmabuf failed: %s", strerror(errno));
        goto done;
    }

    {
        jclass imgCls = (*env)->GetObjectClass(env, image);
        jmethodID getW = (*env)->GetMethodID(env, imgCls, "getWidth", "()I");
        jmethodID getH = (*env)->GetMethodID(env, imgCls, "getHeight", "()I");
        jmethodID getPlanes = (*env)->GetMethodID(
            env, imgCls, "getPlanes", "()[Landroid/media/Image$Plane;");
        jobjectArray planes =
            (*env)->CallObjectMethod(env, image, getPlanes);
        jclass planeCls = (*env)->FindClass(env, "android/media/Image$Plane");
        jmethodID getBuf = (*env)->GetMethodID(
            env, planeCls, "getBuffer", "()Ljava/nio/ByteBuffer;");
        jmethodID getRowStride =
            (*env)->GetMethodID(env, planeCls, "getRowStride", "()I");
        jmethodID getPixelStride =
            (*env)->GetMethodID(env, planeCls, "getPixelStride", "()I");
        jsize nplanes = planes ? (*env)->GetArrayLength(env, planes) : 0;
        uint8_t *dst = map;
        int w = s->width, h = s->height;
        int iw = (*env)->CallIntMethod(env, image, getW);
        int ih = (*env)->CallIntMethod(env, image, getH);
        int uv_w, rows, ok = 0;

        /* The codec may hand out a cropped image; never read past it. */
        if (iw > 0 && iw < w)
            w = iw;
        if (ih > 0 && ih < h)
            h = ih;
        uv_w = (w + 1) / 2;
        rows = (h + 1) / 2;

        if (nplanes >= 2) {
            jobject p0 = (*env)->GetObjectArrayElement(env, planes, 0);
            jobject b0 = (*env)->CallObjectMethod(env, p0, getBuf);
            uint8_t *yp = (*env)->GetDirectBufferAddress(env, b0);
            int yrs = (*env)->CallIntMethod(env, p0, getRowStride);
            jobject p1 = (*env)->GetObjectArrayElement(env, planes, 1);
            jobject b1 = (*env)->CallObjectMethod(env, p1, getBuf);
            uint8_t *uvp = (*env)->GetDirectBufferAddress(env, b1);
            int urs = (*env)->CallIntMethod(env, p1, getRowStride);
            int ups = (*env)->CallIntMethod(env, p1, getPixelStride);
            int row, x;

            if (yp && uvp && yrs >= w && urs >= uv_w * 2 && ups > 0) {
                for (row = 0; row < h; row++)
                    memcpy(dst + (size_t)row * s->y_stride,
                           yp + (size_t)row * yrs, (size_t)w);
                if (ups == 2) {
                    for (row = 0; row < rows; row++)
                        memcpy(dst + s->uv_off + (size_t)row * s->uv_stride,
                               uvp + (size_t)row * urs, (size_t)uv_w * 2);
                } else if (ups == 1) {
                    for (row = 0; row < rows; row++) {
                        const uint8_t *src = uvp + (size_t)row * urs;
                        uint8_t *out = dst + s->uv_off +
                                       (size_t)row * s->uv_stride;
                        for (x = 0; x < uv_w; x++) {
                            out[2 * x] = src[x];
                            out[2 * x + 1] = src[x + uv_w];
                        }
                    }
                }
                if (ups == 1 || ups == 2)
                    ok = 1;
            }
        }
        if (!ok) {
            LOGW("unusable image planes (%d planes)", (int)nplanes);
            goto done;
        }
    }

    m.fourcc = DRM_FORMAT_NV12;
    m.width = (uint32_t)s->width;
    m.height = (uint32_t)s->height;
    m.y_stride = (uint32_t)s->y_stride;
    m.uv_stride = (uint32_t)s->uv_stride;
    m.y_off = 0;
    m.uv_off = (uint32_t)s->uv_off;
    if (send_msg(s->fd, MSG_FRAME, &m, sizeof(m), fd) == 0)
        sent = 1;
    else
        LOGW("frame send failed: %s", strerror(errno));

done:
    if (map != MAP_FAILED)
        munmap(map, len);
    if (fd >= 0)
        close(fd);
    if (image) {
        jclass imgCls = (*env)->GetObjectClass(env, image);
        jmethodID cls = (*env)->GetMethodID(env, imgCls, "close", "()V");
        (*env)->CallVoidMethod(env, image, cls);
    }
    (*env)->PopLocalFrame(env, NULL);
    /* Every picture must be answered or vaSyncSurface() waits forever. */
    if (!sent)
        send_msg(s->fd, MSG_FRAME, &m, sizeof(m), -1);
}

static int session_configure(Session *s, JNIEnv *env, int profile, int w,
                             int h, const uint8_t *extradata, int edlen)
{
    const char *mime = mime_from_profile(profile);
    jclass irCls;
    jmethodID newInst, getSurface;
    jobject reader = NULL, surface = NULL;
    AMediaFormat *fmt;
    ANativeWindow *win;
    media_status_t st;

    if (!mime) {
        LOGE("unsupported VA profile %d", profile);
        return -1;
    }
    s->width = w;
    s->height = h;
    s->y_stride = (w + 63) & ~63;
    s->uv_stride = s->y_stride;
    s->uv_off = s->y_stride * h;

    irCls = (*env)->FindClass(env, "android/media/ImageReader");
    if (!irCls)
        return -1;
    newInst = (*env)->GetStaticMethodID(
        env, irCls, "newInstance", "(IIII)Landroid/media/ImageReader;");
    reader = (*env)->CallStaticObjectMethod(env, irCls, newInst, (jint)w,
                                            (jint)h, (jint)35, (jint)6);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        LOGE("ImageReader.newInstance failed");
        return -1;
    }
    s->reader = (*env)->NewGlobalRef(env, reader);
    getSurface = (*env)->GetMethodID(env, irCls, "getSurface",
                                     "()Landroid/view/Surface;");
    surface = (*env)->CallObjectMethod(env, reader, getSurface);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        LOGE("ImageReader.getSurface failed");
        return -1;
    }
    s->surface = (*env)->NewGlobalRef(env, surface);
    win = ANativeWindow_fromSurface(env, surface);
    if (!win) {
        LOGE("ANativeWindow_fromSurface failed");
        return -1;
    }
    s->window = win;

    s->codec = AMediaCodec_createDecoderByType(mime);
    if (!s->codec) {
        LOGE("no %s decoder", mime);
        return -1;
    }
    fmt = AMediaFormat_new();
    AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, mime);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, w);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, h);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_MAX_INPUT_SIZE,
                          w * h / 2 + 65536);
    if (edlen > 0)
        AMediaFormat_setBuffer(fmt, "csd-0", extradata, (size_t)edlen);
    st = AMediaCodec_configure(s->codec, fmt, win, NULL, 0);
    AMediaFormat_delete(fmt);
    if (st != AMEDIA_OK) {
        LOGE("configure failed: %d", (int)st);
        return -1;
    }
    st = AMediaCodec_start(s->codec);
    if (st != AMEDIA_OK) {
        LOGE("start failed: %d", (int)st);
        return -1;
    }
    s->configured = 1;
    LOGI("decoding %s %dx%d (extradata %d bytes)", mime, w, h, edlen);
    return 0;
}

static void session_drain(Session *s, JNIEnv *env)
{
    AMediaCodecBufferInfo info;

    for (;;) {
        ssize_t idx = AMediaCodec_dequeueOutputBuffer(s->codec, &info, 0);
        if (idx == AMEDIACODEC_INFO_TRY_AGAIN_LATER)
            break;
        if (idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED ||
            idx == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED)
            continue;
        if (idx < 0)
            break;
        AMediaCodec_releaseOutputBuffer(s->codec, (size_t)idx, true);
        session_send_frame(s, env, (uint64_t)info.presentationTimeUs);
        if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM)
            break;
    }
}

static int session_feed(Session *s, JNIEnv *env, uint64_t pts,
                        const uint8_t *data, size_t len)
{
    int attempt;

    (void)env;
    /* All input buffers can be busy while frames wait for us; draining
     * output before retrying is what makes room for the next picture. */
    for (attempt = 0; attempt < 5; attempt++) {
        ssize_t idx = AMediaCodec_dequeueInputBuffer(s->codec, 200000);
        size_t cap = 0;
        uint8_t *buf;

        if (idx < 0) {
            session_drain(s, env);
            continue;
        }
        buf = AMediaCodec_getInputBuffer(s->codec, (size_t)idx, &cap);
        if (!buf || cap < len) {
            LOGW("input buffer too small (%zu < %zu)", cap, len);
            AMediaCodec_queueInputBuffer(s->codec, (size_t)idx, 0, 0,
                                         (int64_t)pts,
                                         AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
            return -1;
        }
        memcpy(buf, data, len);
        if (AMediaCodec_queueInputBuffer(s->codec, (size_t)idx, 0, len,
                                         (int64_t)pts, 0) != AMEDIA_OK) {
            LOGE("queueInputBuffer failed");
            return -1;
        }
        s->fed++;
        return 0;
    }
    LOGW("no input buffer for pts %llu", (unsigned long long)pts);
    return -1;
}

static void session_send_empty(Session *s, uint64_t pts)
{
    FrameMsg m;
    memset(&m, 0, sizeof(m));
    m.pts = pts;
    send_msg(s->fd, MSG_FRAME, &m, sizeof(m), -1);
}

/* MediaCodec produces output asynchronously, so a single non-blocking drain
 * right after feeding usually finds nothing.  Poll until the frame with this
 * picture's timestamp shows up (or the stream ends / we give up) so every
 * picture gets exactly one answer and vaSyncSurface() cannot hang. */
static void session_wait_frame(Session *s, JNIEnv *env, uint64_t pts)
{
    int64_t waited_us = 0;
    int done = 0;

    while (!done && waited_us < 4000000) {
        AMediaCodecBufferInfo info;
        ssize_t idx = AMediaCodec_dequeueOutputBuffer(s->codec, &info, 5000);

        if (idx == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
            waited_us += 5000;
            continue;
        }
        if (idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED ||
            idx == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED)
            continue;
        if (idx < 0) {
            LOGW("decoder error while waiting for pts %llu",
                 (unsigned long long)pts);
            s->failed = 1;
            session_send_empty(s, pts);
            return;
        }
        if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
            AMediaCodec_releaseOutputBuffer(s->codec, (size_t)idx, false);
            session_send_empty(s, pts);
            return;
        }
        AMediaCodec_releaseOutputBuffer(s->codec, (size_t)idx, true);
        session_send_frame(s, env, (uint64_t)info.presentationTimeUs);
        if ((uint64_t)info.presentationTimeUs == pts)
            done = 1;
    }
    if (!done) {
        LOGW("no output for pts %llu in 4s", (unsigned long long)pts);
        session_send_empty(s, pts);
    }
}

static void *session_main(void *arg)
{
    Session *s = arg;
    JNIEnv *env = NULL;

    (*g_vm)->AttachCurrentThread(g_vm, &env, NULL);
    LOGI("session started");

    for (;;) {
        MsgHdr hdr;
        uint8_t *payload;

        if (read_full(s->fd, &hdr, sizeof(hdr)))
            break;
        if (hdr.len > 32 * 1024 * 1024)
            break;
        payload = malloc(hdr.len ? hdr.len : 1);
        if (!payload)
            break;
        if (hdr.len && read_full(s->fd, payload, hdr.len)) {
            free(payload);
            break;
        }

        if (hdr.type == MSG_DECODE) {
            uint32_t profile = 0, w = 0, h = 0, edlen = 0, n = 0;
            uint64_t pts = 0;
            size_t off = 0;

            if (hdr.len >= 20) {
                memcpy(&profile, payload + off, 4); off += 4;
                memcpy(&w, payload + off, 4); off += 4;
                memcpy(&h, payload + off, 4); off += 4;
                memcpy(&pts, payload + off, 8); off += 8;
                memcpy(&edlen, payload + off, 4); off += 4;
            }
            if (off + edlen > hdr.len) {
                free(payload);
                break;
            }
            if (!s->configured && !s->failed) {
                if (session_configure(s, env, (int)profile, (int)w, (int)h,
                                      payload + off, (int)edlen) < 0)
                    s->failed = 1;
            }
            off += edlen;
            if (off + 4 <= hdr.len) {
                memcpy(&n, payload + off, 4);
                off += 4;
            }
            if (!s->failed) {
                int h264 = profile_is_h264((int)profile);
                size_t o = off, total = 0;
                uint32_t i;
                uint8_t *frame = NULL;
                int fed = 0;

                /* Per slice: [AnnexB start code if H.264][u32 len][data] */
                for (i = 0; i < n && o + 8 + (h264 ? 4 : 0) <= hdr.len; i++) {
                    uint32_t l;
                    if (h264)
                        o += 4;
                    memcpy(&l, payload + o, 4);
                    o += 4;
                    if (l > hdr.len - o)
                        break;
                    total += l + (h264 ? 4 : 0);
                    o += l;
                }
                if (total && o <= hdr.len) {
                    frame = malloc(total);
                    if (frame) {
                        size_t q = off, w2 = 0;
                        for (i = 0; i < n && q + 8 + (h264 ? 4 : 0) <= hdr.len;
                             i++) {
                            uint32_t l;
                            if (h264) {
                                memcpy(frame + w2, payload + q, 4);
                                w2 += 4;
                                q += 4;
                            }
                            memcpy(&l, payload + q, 4);
                            q += 4;
                            if (l > hdr.len - q || w2 + l > total)
                                break;
                            memcpy(frame + w2, payload + q, l);
                            w2 += l;
                            q += l;
                        }
                        if (w2 && session_feed(s, env, pts, frame, w2) == 0)
                            fed = 1;
                        free(frame);
                    }
                }
                if (!fed) {
                    /* Nothing usable arrived: answer now so the guest does
                     * not wait for a frame that will never be produced. */
                    send_msg(s->fd, MSG_ACK, NULL, 0, -1);
                    session_drain(s, env);
                    session_send_empty(s, pts);
                    free(payload);
                    continue;
                }
            }
            send_msg(s->fd, MSG_ACK, NULL, 0, -1);
            if (s->failed)
                session_send_empty(s, pts);
            else
                session_wait_frame(s, env, pts);
        } else if (hdr.type == MSG_EOS) {
            if (s->configured && !s->failed) {
                ssize_t idx = AMediaCodec_dequeueInputBuffer(s->codec, 20000);
                if (idx >= 0)
                    AMediaCodec_queueInputBuffer(s->codec, (size_t)idx, 0, 0,
                                                 0,
                                                 AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                session_drain(s, env);
            }
        } else if (hdr.type == MSG_CLOSE) {
            free(payload);
            break;
        }
        free(payload);
    }

    if (s->codec) {
        AMediaCodec_stop(s->codec);
        AMediaCodec_delete(s->codec);
    }
    if (s->window)
        ANativeWindow_release(s->window);
    if (s->reader)
        (*env)->DeleteGlobalRef(env, s->reader);
    if (s->surface)
        (*env)->DeleteGlobalRef(env, s->surface);
    close(s->fd);
    LOGI("session closed after %lld frames", (long long)s->fed);
    free(s);
    (*g_vm)->DetachCurrentThread(g_vm);
    return NULL;
}

static void *listen_thread(void *arg)
{
    (void)arg;
    while (!g_stop) {
        int c = accept(g_listen_fd, NULL, NULL);
        Session *s;

        if (c < 0) {
            if (errno == EINTR)
                continue;
            usleep(50000);
            continue;
        }
        s = calloc(1, sizeof(*s));
        if (!s) {
            close(c);
            continue;
        }
        s->fd = c;
        if (pthread_create(&s->th_dummy, NULL, session_main, s) != 0) {
            close(c);
            free(s);
            continue;
        }
        pthread_detach(s->th_dummy);
    }
    return NULL;
}

JNIEXPORT jint JNICALL Java_dev_box_MediaBridge_nativeStart(JNIEnv *env,
                                                           jclass cls,
                                                           jstring path)
{
    const char *p;
    struct sockaddr_un sa;
    int fd;

    (void)cls;
    if (g_listen_fd >= 0)
        return 0;
    p = (*env)->GetStringUTFChars(env, path, NULL);
    if (!p)
        return -1;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, p, sizeof(sa.sun_path) - 1);
    (*env)->ReleaseStringUTFChars(env, path, p);

    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    unlink(sa.sun_path);
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        LOGE("bind %s failed: %s", sa.sun_path, strerror(errno));
        close(fd);
        return -1;
    }
    chmod(sa.sun_path, 0666);
    if (listen(fd, 8) < 0) {
        close(fd);
        return -1;
    }
    (*env)->GetJavaVM(env, &g_vm);
    g_listen_fd = fd;
    g_stop = 0;
    if (pthread_create(&g_listen_thread, NULL, listen_thread, NULL) != 0) {
        close(fd);
        g_listen_fd = -1;
        return -1;
    }
    LOGI("listening on %s", sa.sun_path);
    return 0;
}

JNIEXPORT void JNICALL Java_dev_box_MediaBridge_nativeStop(JNIEnv *env,
                                                           jclass cls)
{
    (void)env;
    (void)cls;
    g_stop = 1;
    if (g_listen_fd >= 0) {
        close(g_listen_fd);
        g_listen_fd = -1;
    }
}

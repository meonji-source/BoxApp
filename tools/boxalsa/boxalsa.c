/*
 * An ALSA output device for the guest. Programs play through ALSA's default device; this one hands what they write to a
 * named pipe (raw 48 kHz 16-bit stereo) that the app plays with an AudioTrack (AudioBridge.kt).
 *
 * Why not ALSA's own "file" plugin with a "null" slave: the null device accepts data at any speed, so the program's write
 * blocked on the pipe while it held the audio backend's lock, and Firefox asking where the audio is (its video clock) waited
 * behind it. The video then arrived in steps of 100 to 200 ms. Here a write only copies into a ring and returns; a thread
 * of our own does the blocking write, and the position handed back is what that thread has really delivered.
 *
 * Use: pcm_type.box { lib "/nb/libboxalsa.so" }   pcm.box_out { type box file "/tmp/box-audio.pcm" }
 */
#define _GNU_SOURCE
#include <alsa/asoundlib.h>
#include <alsa/pcm_external.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>

#define FRAME 4            /* 16-bit stereo */
#define CHUNK 480          /* frames per write to the pipe: 10 ms */
#define LATENCY 5000       /* frames the pipe and the app's AudioTrack hold: reported as delay */

typedef struct {
    snd_pcm_ioplug_t io;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    unsigned char *ring;
    uint64_t cap;                  /* frames */
    uint64_t written, played;      /* frames since prepare */
    uint64_t reported;             /* what pointer() has told ALSA so far (never more than a lap ahead) */
    unsigned gen;                  /* changes at prepare, so a write in flight does not count */
    int running, quit, efd, fd;
    pthread_t th;
    char path[256];
} box_t;

static void *pump(void *arg) {
    box_t *b = arg;
    unsigned char tmp[CHUNK * FRAME];
    pthread_mutex_lock(&b->mu);
    for (;;) {
        while (!b->quit && !(b->running && b->written > b->played)) pthread_cond_wait(&b->cv, &b->mu);
        if (b->quit) break;
        uint64_t n = b->written - b->played;
        if (n > CHUNK) n = CHUNK;
        uint64_t at = b->played % b->cap, first = b->cap - at;
        if (first > n) first = n;
        memcpy(tmp, b->ring + at * FRAME, first * FRAME);
        if (n > first) memcpy(tmp + first * FRAME, b->ring, (n - first) * FRAME);
        unsigned gen = b->gen;
        pthread_mutex_unlock(&b->mu);

        if (b->fd < 0) {
            /* No reader (the app is not running): do not wait for one, play into nothing at real time. */
            b->fd = open(b->path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
            if (b->fd >= 0) fcntl(b->fd, F_SETFL, fcntl(b->fd, F_GETFL) & ~O_NONBLOCK);
        }
        if (b->fd < 0) usleep(n * 1000000ull / 48000);
        else {
            size_t len = n * FRAME, off = 0;
            while (off < len) {
                ssize_t r = write(b->fd, tmp + off, len - off);
                if (r > 0) off += r;
                else if (r < 0 && errno == EINTR) continue;
                else { close(b->fd); b->fd = -1; break; }   /* the reader went away */
            }
        }

        pthread_mutex_lock(&b->mu);
        if (gen == b->gen) {
            b->played += n;
            uint64_t one = 1;
            if (write(b->efd, &one, sizeof one) < 0) { /* full is fine */ }
        }
    }
    pthread_mutex_unlock(&b->mu);
    return NULL;
}

static int box_start(snd_pcm_ioplug_t *io) {
    box_t *b = io->private_data;
    pthread_mutex_lock(&b->mu); b->running = 1; pthread_cond_signal(&b->cv); pthread_mutex_unlock(&b->mu);
    return 0;
}

static int box_stop(snd_pcm_ioplug_t *io) {
    box_t *b = io->private_data;
    pthread_mutex_lock(&b->mu); b->running = 0; pthread_mutex_unlock(&b->mu);
    return 0;
}

static snd_pcm_sframes_t box_pointer(snd_pcm_ioplug_t *io) {
    box_t *b = io->private_data;
    pthread_mutex_lock(&b->mu);
    snd_pcm_sframes_t p = 0;
    if (b->cap) {
        /* ALSA only sees the position inside the buffer, so a whole lap between two looks would read as no progress. */
        uint64_t adv = b->played - b->reported;
        if (adv > b->cap - 1) adv = b->cap - 1;
        b->reported += adv;
        p = (snd_pcm_sframes_t)(b->reported % b->cap);
    }
    pthread_mutex_unlock(&b->mu);
    return p;
}

static snd_pcm_sframes_t box_transfer(snd_pcm_ioplug_t *io, const snd_pcm_channel_area_t *areas, snd_pcm_uframes_t offset, snd_pcm_uframes_t size) {
    box_t *b = io->private_data;
    int is_float = io->format == SND_PCM_FORMAT_FLOAT_LE;
    size_t in_frame = is_float ? 8 : FRAME;
    const unsigned char *src = (const unsigned char *)areas->addr + (areas->first + (size_t)areas->step * offset) / 8;
    pthread_mutex_lock(&b->mu);
    uint64_t room = b->cap - (b->written - b->played);
    if (size > room) size = room;
    uint64_t at = b->written % b->cap;
    for (uint64_t f = 0; f < size; f++) {
        int16_t *dst = (int16_t *)(b->ring + ((at + f) % b->cap) * FRAME);
        if (is_float) {
            float v[2];
            memcpy(v, src + f * in_frame, sizeof v);
            for (int c = 0; c < 2; c++) {
                float x = v[c] * 32767.0f;
                dst[c] = x > 32767.0f ? 32767 : x < -32768.0f ? -32768 : (int16_t)x;
            }
        } else memcpy(dst, src + f * in_frame, FRAME);
    }
    b->written += size;
    pthread_cond_signal(&b->cv);
    pthread_mutex_unlock(&b->mu);
    return size;
}

static int box_hw_params(snd_pcm_ioplug_t *io, snd_pcm_hw_params_t *params) {
    (void)params;
    box_t *b = io->private_data;
    pthread_mutex_lock(&b->mu);
    free(b->ring);
    b->cap = io->buffer_size;
    b->ring = calloc(b->cap, FRAME);
    b->written = b->played = b->reported = 0; b->gen++;
    pthread_mutex_unlock(&b->mu);
    return b->ring ? 0 : -ENOMEM;
}

static int box_prepare(snd_pcm_ioplug_t *io) {
    box_t *b = io->private_data;
    uint64_t v;
    pthread_mutex_lock(&b->mu);
    b->written = b->played = b->reported = 0; b->gen++;
    pthread_mutex_unlock(&b->mu);
    if (read(b->efd, &v, sizeof v) < 0) { /* nothing queued */ }
    v = 1;
    if (write(b->efd, &v, sizeof v) < 0) { /* already signalled */ }   /* the first poll says: room to write */
    return 0;
}

static int box_drain(snd_pcm_ioplug_t *io) {
    box_t *b = io->private_data;
    for (int i = 0; i < 400; i++) {   /* at most two seconds */
        pthread_mutex_lock(&b->mu);
        int done = b->played >= b->written || !b->running;
        pthread_mutex_unlock(&b->mu);
        if (done) break;
        usleep(5000);
    }
    return 0;
}

static int box_delay(snd_pcm_ioplug_t *io, snd_pcm_sframes_t *delayp) {
    box_t *b = io->private_data;
    pthread_mutex_lock(&b->mu);
    *delayp = (snd_pcm_sframes_t)(b->written - b->played) + (b->running ? LATENCY : 0);
    pthread_mutex_unlock(&b->mu);
    return 0;
}

static int box_poll_revents(snd_pcm_ioplug_t *io, struct pollfd *pfd, unsigned int nfds, unsigned short *revents) {
    (void)pfd; (void)nfds;
    box_t *b = io->private_data;
    uint64_t v;
    if (read(b->efd, &v, sizeof v) < 0) { /* nothing queued */ }
    pthread_mutex_lock(&b->mu);
    uint64_t avail = b->cap - (b->written - b->played);
    pthread_mutex_unlock(&b->mu);
    *revents = avail >= io->period_size ? POLLOUT : 0;
    return 0;
}

static int box_close(snd_pcm_ioplug_t *io) {
    box_t *b = io->private_data;
    pthread_mutex_lock(&b->mu); b->quit = 1; pthread_cond_signal(&b->cv); pthread_mutex_unlock(&b->mu);
    pthread_join(b->th, NULL);
    if (b->fd >= 0) close(b->fd);
    close(b->efd);
    free(b->ring);
    free(b);
    return 0;
}

static const snd_pcm_ioplug_callback_t callbacks = {
    .start = box_start, .stop = box_stop, .pointer = box_pointer, .transfer = box_transfer, .close = box_close,
    .hw_params = box_hw_params, .prepare = box_prepare, .drain = box_drain, .delay = box_delay, .poll_revents = box_poll_revents,
};

SND_PCM_PLUGIN_DEFINE_FUNC(box) {
    const char *path = "/tmp/box-audio.pcm";
    snd_config_iterator_t i, next;
    snd_config_for_each(i, next, conf) {
        snd_config_t *n = snd_config_iterator_entry(i);
        const char *id;
        if (snd_config_get_id(n, &id) < 0) continue;
        if (!strcmp(id, "file") && snd_config_get_string(n, &path) < 0) { SNDERR("box: file must be a string"); return -EINVAL; }
    }
    if (stream != SND_PCM_STREAM_PLAYBACK) return -EINVAL;

    box_t *b = calloc(1, sizeof *b);
    if (!b) return -ENOMEM;
    snprintf(b->path, sizeof b->path, "%s", path);
    pthread_mutex_init(&b->mu, NULL);
    pthread_cond_init(&b->cv, NULL);
    b->fd = -1;
    b->efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (b->efd < 0) { free(b); return -errno; }
    signal(SIGPIPE, SIG_IGN);   /* a reader that went away is an error from write, not a signal */

    b->io.version = SND_PCM_IOPLUG_VERSION;
    b->io.name = "Box";
    b->io.callback = &callbacks;
    b->io.private_data = b;
    b->io.poll_fd = b->efd;
    b->io.poll_events = POLLIN;
    b->io.mmap_rw = 0;
    int err = snd_pcm_ioplug_create(&b->io, name, stream, mode);
    if (err < 0) { close(b->efd); free(b); return err; }

    static const unsigned int access[] = { SND_PCM_ACCESS_RW_INTERLEAVED };
    static const unsigned int format[] = { SND_PCM_FORMAT_S16_LE, SND_PCM_FORMAT_FLOAT_LE };
    if ((err = snd_pcm_ioplug_set_param_list(&b->io, SND_PCM_IOPLUG_HW_ACCESS, 1, access)) < 0 ||
        (err = snd_pcm_ioplug_set_param_list(&b->io, SND_PCM_IOPLUG_HW_FORMAT, 2, format)) < 0 ||
        (err = snd_pcm_ioplug_set_param_minmax(&b->io, SND_PCM_IOPLUG_HW_CHANNELS, 2, 2)) < 0 ||
        (err = snd_pcm_ioplug_set_param_minmax(&b->io, SND_PCM_IOPLUG_HW_RATE, 48000, 48000)) < 0 ||
        (err = snd_pcm_ioplug_set_param_minmax(&b->io, SND_PCM_IOPLUG_HW_PERIOD_BYTES, 64, 65536)) < 0 ||
        (err = snd_pcm_ioplug_set_param_minmax(&b->io, SND_PCM_IOPLUG_HW_PERIODS, 2, 16)) < 0 ||
        (err = snd_pcm_ioplug_set_param_minmax(&b->io, SND_PCM_IOPLUG_HW_BUFFER_BYTES, 256, 262144)) < 0) {
        snd_pcm_ioplug_delete(&b->io);
        close(b->efd); free(b);
        return err;
    }
    if (pthread_create(&b->th, NULL, pump, b) != 0) { snd_pcm_ioplug_delete(&b->io); close(b->efd); free(b); return -EAGAIN; }
    *pcmp = b->io.pcm;
    return 0;
}
SND_PCM_PLUGIN_SYMBOL(box);

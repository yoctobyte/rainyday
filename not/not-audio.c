/* not-audio: NOT's sound helper (ticket 0101). NT programs' sound, from NOT's winmm driver (not/drv/notaud.c),
   comes in frames through a FIFO; each stream is played by the host's own player, which talks to its sound server
   (PipeWire: pw-cat; PulseAudio: pacat), fed through a pipe: the player reads as fast as it plays, which holds the
   FIFO, and so the program, back. Or kept: the file backend writes each stream's samples to DIR/stream-ID.raw and
   a line for each in DIR/audio.log (its format; at its close its bytes and their FNV-1a hash), for the tests.
   The master volume (stream 0's VOLUME frames: the mixer's) is applied here, to 16-bit and float samples.
     not-audio [FIFO]           (default $NOT_STATE/audio, NOT_STATE default /var/lib/not)
     NOT_AUDIO=pw-cat|pacat|file:DIR|none     (default pw-cat, else pacat, if in PATH) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAGIC 0x41544f4e
#define NSTREAM 64

static struct stream {
    uint32_t id;                        /* (0: free) */
    int fd;
    pid_t pid;
    uint32_t rate;
    uint16_t ch, bits, isfloat;
    uint64_t bytes, hash;
} st[NSTREAM];
static char backend[256], dir[4096];
static uint32_t vol_l = 0xFFFF, vol_r = 0xFFFF, mute;

static int readn(int fd, void *b, size_t n)
{
    size_t k = 0;
    while (k < n) {
        ssize_t r = read(fd, (char *)b + k, n - k);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return -1;
        k += (size_t)r;
    }
    return 0;
}

static void writen(int fd, const void *b, size_t n)
{
    size_t k = 0;
    while (k < n) {
        ssize_t r = write(fd, (const char *)b + k, n - k);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return;                     /* (the player gone: its samples dropped) */
        k += (size_t)r;
    }
}

static int in_path(const char *p)
{
    char *path = getenv("PATH"), buf[4096];
    for (char *s = path ? strdup(path) : 0, *t = s ? strtok(s, ":") : 0; t; t = strtok(0, ":")) {
        snprintf(buf, sizeof buf, "%s/%s", t, p);
        if (!access(buf, X_OK))
            return 1;
    }
    return 0;
}

static void logf_(const char *fmt, uint32_t id, const struct stream *s)
{
    char p[4200];
    snprintf(p, sizeof p, "%s/audio.log", dir);
    FILE *f = fopen(p, "a");
    if (!f)
        return;
    fprintf(f, fmt, id, s->rate, s->ch, s->bits, s->isfloat ? " float" : "", (unsigned long long)s->bytes,
            (unsigned long long)s->hash);
    fclose(f);
}

static void open_stream(uint32_t id, const uint8_t *p)
{
    struct stream *s = 0;
    for (int i = 0; i < NSTREAM; i++)
        if (!st[i].id) {
            s = &st[i];
            break;
        }
    if (!s)
        return;
    memset(s, 0, sizeof *s);
    s->id = id, s->fd = -1, s->hash = 0xcbf29ce484222325ull;
    memcpy(&s->rate, p, 4), memcpy(&s->ch, p + 4, 2), memcpy(&s->bits, p + 6, 2), memcpy(&s->isfloat, p + 8, 2);
    if (!strncmp(backend, "file:", 5)) {
        char f[4200];
        snprintf(f, sizeof f, "%s/stream-%u.raw", dir, id);
        s->fd = open(f, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        logf_("open %u: %u Hz, %u channels, %u bits%s\n", id, s);
        return;
    }
    char rate[16], chs[16], fmt[64];
    const char *f = s->isfloat ? "f32" : s->bits == 8 ? "u8" : s->bits == 24 ? "s24" : s->bits == 32 ? "s32" : "s16";
    snprintf(rate, sizeof rate, "%u", s->rate), snprintf(chs, sizeof chs, "%u", s->ch);
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) < 0)
        return;
    pid_t c = fork();
    if (c == 0) {
        dup2(fds[0], 0);
        if (!strcmp(backend, "pacat")) {
            snprintf(fmt, sizeof fmt, "--format=%s%s", f, s->bits == 8 && !s->isfloat ? "" : "le");
            char r2[32], c2[32];
            snprintf(r2, sizeof r2, "--rate=%s", rate), snprintf(c2, sizeof c2, "--channels=%s", chs);
            execlp("pacat", "pacat", "--raw", fmt, r2, c2, "--client-name=NOT", (char *)0);
        } else {
            execlp("pw-cat", "pw-cat", "--playback", "--format", f, "--rate", rate, "--channels", chs, "-", (char *)0);
        }
        _exit(127);
    }
    close(fds[0]);
    s->pid = c, s->fd = fds[1];
}

static void scale(struct stream *s, uint8_t *b, size_t n)
{
    if (!mute && vol_l == 0xFFFF && vol_r == 0xFFFF)
        return;
    uint32_t v[2] = { mute ? 0 : vol_l, mute ? 0 : vol_r };
    if (s->isfloat && s->bits == 32) {
        for (size_t i = 0; i + 4 <= n; i += 4) {
            float x;
            memcpy(&x, b + i, 4);
            x *= v[(i / 4) % s->ch % 2] / 65535.0f;
            memcpy(b + i, &x, 4);
        }
    } else if (s->bits == 16) {
        for (size_t i = 0; i + 2 <= n; i += 2) {
            int16_t x;
            memcpy(&x, b + i, 2);
            x = (int16_t)(x * (int32_t)v[(i / 2) % s->ch % 2] / 65535);
            memcpy(b + i, &x, 2);
        }
    }
}

static struct stream *find(uint32_t id)
{
    for (int i = 0; i < NSTREAM; i++)
        if (st[i].id == id)
            return &st[i];
    return 0;
}

int main(int argc, char **argv)
{
    const char *be = getenv("NOT_AUDIO"), *state = getenv("NOT_STATE");
    char fifo[4096];
    snprintf(fifo, sizeof fifo, "%s", argc > 1 ? argv[1] : "");
    if (!*fifo)
        snprintf(fifo, sizeof fifo, "%s/audio", state ? state : "/var/lib/not");
    if (!be || !*be)
        be = in_path("pw-cat") ? "pw-cat" : in_path("pacat") ? "pacat" : "none";
    snprintf(backend, sizeof backend, "%s", be);
    if (!strcmp(backend, "none")) {
        fprintf(stderr, "not-audio: no player (pw-cat, pacat) and no NOT_AUDIO: no sound\n");
        return 0;
    }
    if (!strncmp(backend, "file:", 5)) {
        snprintf(dir, sizeof dir, "%s", backend + 5);
        mkdir(dir, 0755);
    }
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);           /* (the players: nobody waits for them) */
    unlink(fifo);
    if (mkfifo(fifo, 0666) < 0) {
        perror("not-audio: mkfifo");
        return 1;
    }
    chmod(fifo, 0666);
    int fd = open(fifo, O_RDWR | O_CLOEXEC);  /* (a reader always: NOT's programs never see it closed) */
    if (fd < 0) {
        perror("not-audio: the FIFO");
        return 1;
    }
    fprintf(stderr, "not-audio: %s, playing with %s\n", fifo, backend);
    static uint8_t buf[65536];
    for (;;) {
        uint8_t h[16];
        if (readn(fd, h, 16) < 0)
            return 1;
        uint32_t magic, id;
        uint16_t type, len;
        memcpy(&magic, h, 4), memcpy(&id, h + 4, 4), memcpy(&type, h + 8, 2), memcpy(&len, h + 10, 2);
        if (magic != MAGIC || readn(fd, buf, len) < 0) {
            fprintf(stderr, "not-audio: a bad frame: resynchronising\n");
            continue;                   /* (frames are written whole: this does not happen) */
        }
        struct stream *s = find(id);
        switch (type) {
        case 1:
            if (len >= 10 && !s)
                open_stream(id, buf);
            break;
        case 2:
            if (s && s->fd >= 0) {
                for (uint16_t i = 0; i < len; i++)
                    s->hash = (s->hash ^ buf[i]) * 0x100000001b3ull;
                s->bytes += len;
                scale(s, buf, len);
                writen(s->fd, buf, len);
            }
            break;
        case 3:
            if (s) {
                if (dir[0])
                    logf_("close %u: %u Hz, %u channels, %u bits%s, %llu bytes, hash %016llx\n", id, s);
                if (s->fd >= 0)
                    close(s->fd);
                s->id = 0;
            }
            break;
        case 4:
            if (len >= 12 && id == 0) {
                memcpy(&vol_l, buf, 4), memcpy(&vol_r, buf + 4, 4), memcpy(&mute, buf + 8, 4);
                if (dir[0]) {
                    char p[4200];
                    snprintf(p, sizeof p, "%s/audio.log", dir);
                    FILE *f = fopen(p, "a");
                    if (f) {
                        fprintf(f, "volume %u %u mute %u\n", vol_l, vol_r, mute);
                        fclose(f);
                    }
                }
            }
            break;
        }
    }
}

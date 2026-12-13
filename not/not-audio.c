/* not-audio: NOT's sound helper (ticket 0101). NT programs' sound, from NOT's winmm driver (not/drv/notaud.c),
   comes in frames through a FIFO; each stream is played by the host's own player, which talks to its sound server
   (PipeWire: pw-cat; PulseAudio: pacat), fed through a pipe: the player reads as fast as it plays, which holds the
   FIFO, and so the program, back. Or kept: the file backend writes each stream's samples to DIR/stream-ID.raw and
   a line for each in DIR/audio.log (its format; at its close its bytes and their FNV-1a hash), for the tests,
   taking them at the pace they would play, as the null sink does.
   The master volume (stream 0's VOLUME frames: the mixer's) is applied here, to 16-bit and float samples.
   With no sound server and no sound card, or when a stream's player goes: the null sink, the samples dropped at
   the pace they would have played (programs' positions and timing as with a card; 0124).
     not-audio [FIFO]           (default $NOT_STATE/audio, NOT_STATE default /var/lib/not)
     NOT_AUDIO=pw-cat|pacat|aplay|null|file:DIR|none     (default: the first that is there: PipeWire's socket and
                                pw-cat, PulseAudio's and pacat, a sound card's playback device and aplay (ALSA),
                                else null; none: no helper, no FIFO) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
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
    int null;                           /* the null sink's: no player, paced by the clock */
    int paced;                          /* the file backend's: kept, and paced as the null sink is (0141: unpaced,
                                           a DirectSound buffer played out before a program could see it move) */
    double due;                         /* (null) when what it was given has played (CLOCK_MONOTONIC seconds) */
    double t0;                          /* (null) its first samples' time */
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

static int writen(int fd, const void *b, size_t n)
{
    size_t k = 0;
    while (k < n) {
        ssize_t r = write(fd, (const char *)b + k, n - k);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return -1;                  /* (the player gone) */
        k += (size_t)r;
    }
    return 0;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

/* the null sink: n bytes taken as they would play; the reader held back while more than 0.2 s is queued */
static void null_take(struct stream *s, size_t n)
{
    double rate = (double)s->rate * s->ch * (s->bits / 8 ? s->bits / 8 : 1), t = now();
    if (rate <= 0)
        return;
    if (!s->t0)
        s->t0 = t;
    if (s->due < t)
        s->due = t;                     /* (an underrun: it starts again from now) */
    s->due += (double)n / rate;
    double wait = s->due - t - 0.2;
    if (wait > 0) {
        struct timespec d = { (time_t)wait, (long)((wait - (time_t)wait) * 1e9) };
        while (nanosleep(&d, &d) < 0 && errno == EINTR)
            ;
    }
}

/* is the host's sound there: PipeWire's or PulseAudio's socket (their own environment's, else
   $XDG_RUNTIME_DIR's), a sound card's playback device */
static int server_there(const char *which)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    char p[4200];
    struct stat sb;
    if (!strcmp(which, "pipewire")) {
        const char *r = getenv("PIPEWIRE_REMOTE");
        if (r && *r == '/')
            return !stat(r, &sb);
        snprintf(p, sizeof p, "%s/%s", rt ? rt : "/run/user/0", r && *r ? r : "pipewire-0");
        return !stat(p, &sb) && S_ISSOCK(sb.st_mode);
    }
    if (!strcmp(which, "pulse")) {
        const char *r = getenv("PULSE_SERVER");
        if (r && *r)
            return 1;                   /* (named: pacat's to find) */
        snprintf(p, sizeof p, "%s/pulse/native", rt ? rt : "/run/user/0");
        return !stat(p, &sb) && S_ISSOCK(sb.st_mode);
    }
    for (int c = 0; c < 8; c++)         /* (alsa: /dev/snd/pcmC?D?p) */
        for (int d = 0; d < 8; d++) {
            snprintf(p, sizeof p, "/dev/snd/pcmC%dD%dp", c, d);
            if (!access(p, W_OK))
                return 1;
        }
    return 0;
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
        s->paced = 1;
        logf_("open %u: %u Hz, %u channels, %u bits%s\n", id, s);
        return;
    }
    if (!strcmp(backend, "null")) {
        s->null = 1;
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
        } else if (!strcmp(backend, "aplay")) {
            const char *af = s->isfloat ? "FLOAT_LE" : s->bits == 8 ? "U8" : s->bits == 24 ? "S24_3LE" :
                             s->bits == 32 ? "S32_LE" : "S16_LE";      /* (Windows' 24 bits: packed, 3 bytes) */
            execlp("aplay", "aplay", "-q", "-t", "raw", "-f", af, "-r", rate, "-c", chs, "-", (char *)0);
        } else {
            execlp("pw-cat", "pw-cat", "--playback", "--raw", "--format", f, "--rate", rate, "--channels", chs, "-", (char *)0);
        }
        _exit(127);
    }
    close(fds[0]);
    if (c < 0) {
        close(fds[1]);
        s->null = 1;                    /* (no player: the null sink's pace) */
        return;
    }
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
        be = server_there("pipewire") && in_path("pw-cat") ? "pw-cat" :
             server_there("pulse") && in_path("pacat") ? "pacat" :
             server_there("alsa") && in_path("aplay") ? "aplay" : "null";
    snprintf(backend, sizeof backend, "%s", be);
    if (!strcmp(backend, "none")) {
        fprintf(stderr, "not-audio: NOT_AUDIO=none: no sound\n");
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
                if (s->paced)           /* (the file backend: kept, and taken at the pace it would play, 0141) */
                    null_take(s, len);
                if (writen(s->fd, buf, len) < 0) {
                    fprintf(stderr, "not-audio: stream %u: its player went: the null sink for it\n", id);
                    close(s->fd);
                    s->fd = -1;
                    s->null = 1;
                }
            } else if (s && s->null) {
                for (uint16_t i = 0; i < len; i++)
                    s->hash = (s->hash ^ buf[i]) * 0x100000001b3ull;
                s->bytes += len;
                null_take(s, len);
            }
            break;
        case 3:
            if (s) {
                if (dir[0])
                    logf_("close %u: %u Hz, %u channels, %u bits%s, %llu bytes, hash %016llx\n", id, s);
                if (s->null)            /* (what the null sink took, and in how long: its pace) */
                    fprintf(stderr, "not-audio: null: stream %u: %llu bytes, hash %016llx, %.2f s\n", id,
                            (unsigned long long)s->bytes, (unsigned long long)s->hash, s->t0 ? s->due - s->t0 : 0.0);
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

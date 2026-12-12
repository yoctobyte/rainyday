/* not-audio-test: a stream into not-audio's FIFO as NOT's drivers send it (not/drv/notaud.c's frames), a tone:
   OPEN, DATA, CLOSE. Says the samples' bytes, their FNV-1a hash and how long the writing took (the FIFO holding
   it back: the player's pace). Raw: the samples alone to stdout instead (what the player should get).
     not-audio-test FIFO|raw SECONDS [RATE CHANNELS]   (16-bit, 440 Hz) */
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void frame(int fd, uint32_t id, uint16_t type, const void *p, uint16_t len)
{
    uint8_t f[4096];
    uint32_t magic = 0x41544f4e, z = 0;
    memcpy(f, &magic, 4), memcpy(f + 4, &id, 4), memcpy(f + 8, &type, 2), memcpy(f + 10, &len, 2), memcpy(f + 12, &z, 4);
    if (len)
        memcpy(f + 16, p, len);
    if (write(fd, f, 16u + len) != 16 + len)
        exit(1);
}

int main(int argc, char **argv)
{
    if (argc < 3)
        return 2;
    double secs = atof(argv[2]);
    uint32_t rate = argc > 3 ? (uint32_t)atoi(argv[3]) : 48000;
    uint16_t ch = argc > 4 ? (uint16_t)atoi(argv[4]) : 2;
    int raw = !strcmp(argv[1], "raw"), fd = raw ? 1 : open(argv[1], O_WRONLY);
    if (fd < 0)
        return 1;
    uint32_t id = 0x7e570001, n = (uint32_t)(secs * rate);
    uint8_t o[12] = { 0 };
    uint16_t bits = 16;
    memcpy(o, &rate, 4), memcpy(o + 4, &ch, 2), memcpy(o + 6, &bits, 2);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    if (!raw)
        frame(fd, id, 1, o, 12);
    uint64_t h = 0xcbf29ce484222325ull, bytes = 0;
    int16_t buf[2032];                  /* (a frame's payload: 4064 bytes, whole sample frames) */
    uint32_t per = (uint32_t)(sizeof buf / 2 / ch);
    for (uint32_t i = 0; i < n;) {
        uint32_t k = n - i < per ? n - i : per;
        for (uint32_t j = 0; j < k; j++)
            for (uint16_t c = 0; c < ch; c++)
                buf[j * ch + c] = (int16_t)(8000 * sin(2 * 3.14159265358979 * 440 * (i + j) / rate));
        uint16_t len = (uint16_t)(k * ch * 2);
        for (uint16_t b = 0; b < len; b++)
            h = (h ^ ((uint8_t *)buf)[b]) * 0x100000001b3ull;
        bytes += len;
        if (raw) {
            if (write(1, buf, len) != len)
                return 1;
        } else
            frame(fd, id, 2, buf, len);
        i += k;
    }
    if (!raw)
        frame(fd, id, 3, 0, 0);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    if (!raw)
        printf("not-audio-test: %llu bytes, hash %016llx, written in %.2f s\n", (unsigned long long)bytes,
               (unsigned long long)h, (double)(t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9);
    return 0;
}

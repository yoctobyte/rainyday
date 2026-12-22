/* mapsbigtest: /proc/self/maps past 32 KiB (ticket 0151: the kernel cut a
   generated file there, so a big process's highest regions were missing
   and NOT took mapped pages for unmapped). 1500 regions of their own
   (every other page left out, so none merge): maps is ~110 KiB. Read in
   small pieces, it must hold every region, in order, each once, the
   highest one too. Then, read in pieces while another thread maps and
   unmaps: the pieces are one text (one generation per open file, as
   Linux's seq_file): its lines in order, none twice. Last, 20000 regions
   more: one read takes well under 2 s (the kernel found each line's
   region by a walk of the whole list, n^2 under the kernel lock: with
   NOT's many regions every CPU stopped for minutes; 0153). */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <time.h>

#define N 1500
static char text[4 << 20];

static long readall(size_t piece)
{
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0)
        return -1;
    long len = 0, r;
    while (len < (long)sizeof text - 1 &&
           (r = read(fd, text + len, piece < sizeof text - 1 - len ? piece : sizeof text - 1 - len)) > 0) {
        len += r;
        usleep(0);                      /* (room for the other thread) */
    }
    close(fd);
    text[len] = 0;
    return len;
}

/* the lines' starts strictly rising: in order, none twice */
static int ordered(int *lines)
{
    unsigned long long prev = 0;
    int n = 0;
    for (char *l = text; *l; ) {
        /* (not sscanf: it takes the length of all the text left, for each line) */
        char *m;
        unsigned long long a = strtoull(l, &m, 16), b = *m == '-' ? strtoull(m + 1, 0, 16) : 0;
        if (*m != '-' || (n && a < prev) || b <= a) {
            printf("mapsbigtest: FAIL line %d out of order or broken: %.60s\n", n + 1, l);
            return 0;
        }
        prev = b;
        n++;
        char *e = strchr(l, '\n');
        if (!e) {
            printf("mapsbigtest: FAIL the text ends inside a line: %.60s\n", l);
            return 0;
        }
        l = e + 1;
    }
    *lines = n;
    return 1;
}

static volatile int stop;
static void *churn(void *a)
{
    (void)a;
    while (!stop) {
        void *p = mmap(0, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED)
            munmap(p, 4096);
    }
    return 0;
}

int main(void)
{
    long pg = sysconf(_SC_PAGESIZE);
    char *base = mmap(0, (size_t)(2 * N) * pg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) {
        printf("mapsbigtest: FAIL mmap\n");
        return 1;
    }
    for (int i = 0; i < N; i++)         /* (every other page readable: 2N regions, alternating) */
        mprotect(base + (size_t)(2 * i) * pg, pg, PROT_READ);
    long len = readall(1000);
    int lines = 0;
    if (len < 0 || !ordered(&lines))
        return 1;
    char want[64];
    snprintf(want, sizeof want, "%012llx-", (unsigned long long)(uintptr_t)(base + (size_t)(2 * N - 1) * pg));
    char last[64];
    snprintf(last, sizeof last, "%012llx-", (unsigned long long)(uintptr_t)(base + (size_t)(2 * N - 2) * pg));
    if (len <= 32768 || !strstr(text, want) || !strstr(text, last) || !strstr(text, "[stack]")) {
        printf("mapsbigtest: FAIL maps %ld bytes, %d lines: the highest regions missing (%s %s, [stack])\n",
               len, lines, strstr(text, last) ? "" : last, strstr(text, want) ? "" : want);
        return 1;
    }
    printf("mapsbigtest: maps %ld bytes, %d lines, read in 1000-byte pieces: all there, in order\n", len, lines);
    pthread_t t;
    pthread_create(&t, 0, churn, 0);
    int bad = 0;
    for (int k = 0; k < 20 && !bad; k++) {
        len = readall(512);
        bad = len < 0 || !ordered(&lines) || !strstr(text, "[stack]");
    }
    stop = 1;
    pthread_join(t, 0);
    if (bad) {
        printf("mapsbigtest: FAIL a read in pieces while another thread maps\n");
        return 1;
    }
    printf("mapsbigtest: 20 reads in 512-byte pieces while a thread maps and unmaps: each one whole text\n");
    enum { M = 10000 };
    char *more = mmap(0, (size_t)(2 * M) * pg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (more == MAP_FAILED) {
        printf("mapsbigtest: FAIL mmap 2\n");
        return 1;
    }
    for (int i = 0; i < M; i++)
        mprotect(more + (size_t)(2 * i) * pg, pg, PROT_READ);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    len = readall(65536);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double secs = (double)(t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    if (len < 0 || !ordered(&lines) || lines < 2 * (N + M) || secs > 2.0) {
        printf("mapsbigtest: FAIL %d lines (want %d or more) in %.2f s\n", lines, 2 * (N + M), secs);
        return 1;
    }
    printf("mapsbigtest: %d lines (%ld bytes) read in %.3f s\n", lines, len, secs);
    printf("mapsbigtest: ok\n");
    return 0;
}

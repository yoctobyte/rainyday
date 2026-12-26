/* swapstresstest: swap under load (0216, 0222's swap discard), a few minutes.
   zram0 of 8 MiB (first) and a 128 MiB disk (a loop device on a tmpfs file, swapped
   on with SWAP_FLAG_DISCARD), zswap's pool small so pages go on to the
   disk; four workers in a 24 MiB cgroup, 24 MiB each, for DURATION
   seconds (default 90): pages written and checked at random (all zeros,
   one word repeated, or mixed: zram's three kinds), ranges dropped
   (MADV_DONTNEED: zeros after), made read-only and back, and children
   forked that check a sample (copy-on-write of pages that are out). Run
   with several CPUs (units.sh: QEMU_EXTRA="-smp 4"). Then both swapoffs,
   which bring back nothing (the workers gone), and the counters. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/swap.h>
#include <sys/wait.h>
#include <linux/loop.h>
#include <time.h>
#include <unistd.h>

#define PG 4096UL
#define MB (1UL << 20)
#define WORKERS 4
#define PAGES (24 * MB / PG)

static int fails;

static void check(const char *what, int ok)
{
    printf("swapstresstest: %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        fails++;
}

static int put(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, text, strlen(text)) == (ssize_t)strlen(text) ? 0 : -1;
    close(fd);
    return r;
}

static long vmstat(const char *name)
{
    static char b[4096];
    int fd = open("/proc/vmstat", O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, b, sizeof b - 1) : -1;
    if (fd >= 0)
        close(fd);
    if (n <= 0)
        return -1;
    b[n] = 0;
    char *p = strstr(b, name);
    return p ? atol(p + strlen(name) + 1) : -1;
}

static uint64_t rnd_state;

static uint64_t rnd(void)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 7;
    rnd_state ^= rnd_state << 17;
    return rnd_state;
}

/* page i at version v (0: never written, zeros) of worker w */
static void fill(uint64_t *p, unsigned w, unsigned long i, uint32_t v)
{
    uint64_t h = ((uint64_t)w << 56 | (uint64_t)i << 24 | v) * 0x9E3779B97F4A7C15ull;
    switch (v % 3) {
    case 0:
        memset(p, 0, PG);
        break;
    case 1:
        for (unsigned k = 0; k < PG / 8; k++)
            p[k] = h;
        break;
    default:
        for (unsigned k = 0; k < PG / 8; k++)
            p[k] = h + k * 0x100000001ull;
    }
}

static int same(const uint64_t *p, unsigned w, unsigned long i, uint32_t v)
{
    static uint64_t want[PG / 8];
    fill(want, w, i, v);
    return !memcmp(p, want, PG);
}

static int worker(unsigned w, int seconds)
{
    uint64_t *m = mmap(0, PAGES * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint32_t *ver = calloc(PAGES, sizeof *ver);
    if (m == MAP_FAILED || !ver)
        return 2;
    madvise(m, PAGES * PG, MADV_NOHUGEPAGE);
    rnd_state = 0x1234567 + w * 7919;
    long bad = 0, ops = 0, forks = 0;
    for (unsigned long i = 0; i < PAGES; i++) {       /* (all of it once: the cgroup is a quarter of it) */
        ver[i] = (uint32_t)(i % 5 + 1);
        fill(m + i * (PG / 8), w, i, ver[i]);
    }
    time_t end = time(0) + seconds;
    while (time(0) < end && bad < 10) {
        unsigned long i = rnd() % PAGES;
        uint64_t *p = m + i * (PG / 8);
        switch (rnd() % 256) {
        case 0: {                       /* a range dropped: zeros after */
            unsigned long n = 1 + rnd() % 8;
            if (i + n > PAGES)
                n = PAGES - i;
            madvise(p, n * PG, MADV_DONTNEED);
            for (unsigned long k = 0; k < n; k++)
                ver[i + k] = 0;
            break;
        }
        case 1: case 6: case 7: case 8: case 9: case 10: case 11: case 12: case 13: {                       /* read-only a moment: still as written */
            unsigned long n = 1 + rnd() % 32;
            if (i + n > PAGES)
                n = PAGES - i;
            mprotect(p, n * PG, PROT_READ);
            for (unsigned long k = 0; k < n; k++)
                if (!same(p + k * (PG / 8), w, i + k, ver[i + k]))
                    bad++;
            mprotect(p, n * PG, PROT_READ | PROT_WRITE);
            break;
        }
        case 2: case 3: case 4: case 5:
            if (forks < 40 && rnd() % 64 == 0) {           /* a child checks a sample */
                forks++;
                pid_t c = fork();
                if (c == 0) {
                    int cb = 0;
                    for (int k = 0; k < 256; k++) {
                        unsigned long j = rnd() % PAGES;
                        cb += !same(m + j * (PG / 8), w, j, ver[j]);
                    }
                    _exit(cb ? 1 : 0);
                }
                int st = 0;
                if (c < 0 || waitpid(c, &st, 0) != c || !WIFEXITED(st) || WEXITSTATUS(st))
                    bad++;
            }
            break;
        default:
            if (rnd() & 1) {
                ver[i]++;
                fill(p, w, i, ver[i]);
            } else if (!same(p, w, i, ver[i]))
                bad++;
        }
        ops++;
    }
    for (unsigned long i = 0; i < PAGES; i++)
        bad += !same(m + i * (PG / 8), w, i, ver[i]);
    printf("swapstresstest: (worker %u: %ld operations, %ld forks, %ld pages wrong)\n", w, ops, forks, bad);
    return bad ? 1 : 0;
}

static int loop_attach(const char *file, char *dev, size_t n)
{
    int ctl = open("/dev/loop-control", O_RDWR);
    int k = ctl >= 0 ? ioctl(ctl, LOOP_CTL_GET_FREE) : -1;
    if (ctl >= 0)
        close(ctl);
    if (k < 0)
        return -1;
    snprintf(dev, n, "/dev/loop%d", k);
    int fd = open(dev, O_RDWR), b = open(file, O_RDWR);
    int r = fd >= 0 && b >= 0 ? ioctl(fd, LOOP_SET_FD, b) : -1;
    if (b >= 0)
        close(b);
    return r < 0 ? -1 : fd;
}

int main(int argc, char **argv)
{
    int seconds = argc > 1 ? atoi(argv[1]) : getenv("DURATION") ? atoi(getenv("DURATION")) : 90;
    setvbuf(stdout, 0, _IONBF, 0);      /* (forked workers: no buffered line copied, none lost at _exit) */
    mkdir("/sys", 0755);
    mount("sysfs", "/sys", "sysfs", 0, 0);
    mkdir("/tmp/ss", 0755);
    check("a tmpfs", mount("tmpfs", "/tmp/ss", "tmpfs", 0, "size=140m") == 0);
    int f = open("/tmp/ss/disk", O_RDWR | O_CREAT | O_TRUNC, 0600);
    static uint8_t z[MB];
    int ok = f >= 0;
    for (int i = 0; i < 128 && ok; i++)
        ok = write(f, z, MB) == (ssize_t)MB;
    static uint8_t h[PG];
    uint32_t version = 1, last = 128 * MB / PG - 1;
    memcpy(h + 1024, &version, 4);
    memcpy(h + 1028, &last, 4);
    memcpy(h + PG - 10, "SWAPSPACE2", 10);
    ok = ok && pwrite(f, h, PG, 0) == (ssize_t)PG;
    close(f);
    char dev[32];
    int lf = loop_attach("/tmp/ss/disk", dev, sizeof dev);
    check("a 128 MiB disk with a swap header", ok && lf >= 0);
    check("zram0 8 MiB", put("/sys/block/zram0/disksize", "8M") == 0);
    int zfd = open("/dev/zram0", O_RDWR);
    if (zfd >= 0) {
        memset(h, 0, sizeof h);
        last = 8 * MB / PG - 1;
        memcpy(h + 1024, &version, 4);
        memcpy(h + 1028, &last, 4);
        memcpy(h + PG - 10, "SWAPSPACE2", 10);
        ok = pwrite(zfd, h, PG, 0) == (ssize_t)PG && fsync(zfd) == 0;
        close(zfd);
    }
    check("zram0's swap header", zfd >= 0 && ok);
    check("swapon zram0 (100)", swapon("/dev/zram0", SWAP_FLAG_PREFER | 100) == 0);
    check("swapon the disk (10), discard", swapon(dev, SWAP_FLAG_PREFER | 10 | SWAP_FLAG_DISCARD) == 0);
    put("/sys/module/zswap/parameters/max_pool_percent", "2");
    mkdir("/tmp/sscg", 0755);
    mount("cgroup2", "/tmp/sscg", "cgroup2", 0, 0);
    put("/tmp/sscg/cgroup.subtree_control", "+memory");
    mkdir("/tmp/sscg/w", 0755);
    check("a cgroup of 24 MiB", put("/tmp/sscg/w/memory.max", "24M") == 0);
    long out0 = vmstat("pswpout"), wb0 = vmstat("zswpwb");
    pid_t ws[WORKERS];
    for (unsigned w = 0; w < WORKERS; w++) {
        ws[w] = fork();
        if (ws[w] == 0) {
            char me[16];
            snprintf(me, sizeof me, "%d", getpid());
            put("/tmp/sscg/w/cgroup.procs", me);
            _exit(worker(w, seconds));
        }
    }
    sleep(seconds / 2 > 0 ? seconds / 2 : 1);
    static char mid[2048];
    int mf = open("/proc/swaps", O_RDONLY);
    ssize_t mn = mf >= 0 ? read(mf, mid, sizeof mid - 1) : -1;
    if (mf >= 0)
        close(mf);
    mid[mn > 0 ? mn : 0] = 0;
    for (char *l = strtok(mid, "\n"); l; l = strtok(0, "\n"))
        printf("swapstresstest: (halfway: %s)\n", l);
    int good = 0;
    for (unsigned w = 0; w < WORKERS; w++) {
        int st = 0;
        if (ws[w] > 0 && waitpid(ws[w], &st, 0) == ws[w] && WIFEXITED(st) && WEXITSTATUS(st) == 0)
            good++;
        else
            printf("swapstresstest: (worker %u: status %#x)\n", w, st);
    }
    long out = vmstat("pswpout") - out0, wb = vmstat("zswpwb") - wb0;
    printf("swapstresstest: (pages put out %ld, written on to the disk %ld)\n", out, wb);
    check("every worker's pages as written, through all of it", good == WORKERS);
    check("pages went out, and on to the disk", out > 10000 && wb > 1000);
    check("swapoff the disk", swapoff(dev) == 0);
    check("swapoff zram0", swapoff("/dev/zram0") == 0);
    static char sw[4096];
    int sf = open("/proc/swaps", O_RDONLY);
    ssize_t sn = sf >= 0 ? read(sf, sw, sizeof sw - 1) : -1;
    if (sf >= 0)
        close(sf);
    sw[sn > 0 ? sn : 0] = 0;
    check("/proc/swaps empty after", sn > 0 && !strstr(sw, "/dev/"));
    put("/sys/block/zram0/reset", "1");
    put("/sys/module/zswap/parameters/max_pool_percent", "20");
    rmdir("/tmp/sscg/w");
    put("/tmp/sscg/cgroup.subtree_control", "-memory");
    umount("/tmp/sscg");
    ioctl(lf, LOOP_CLR_FD, 0);
    close(lf);
    umount("/tmp/ss");
    if (fails)
        printf("swapstresstest: FAIL\n");
    else
        printf("swapstresstest: ok\n");
    return fails != 0;
}

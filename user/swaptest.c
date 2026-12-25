/* Rainyday: swap on zram (ticket 0216). /dev/zram0 sized by sysfs, given
   Linux's swap header (as mkswap writes it), swapon. Then:
   - a cgroup's memory.max well below what its process writes: no kill, its
     pages go out (/proc/swaps' Used, meminfo's SwapFree, memory.events'
     oom 0) and every one comes back as written (compressible text, pages
     of zeros, of one word, and incompressible ones);
   - a fork over pages that are out: both read them, the child's writes
     stay its own;
   - mremap moves pages that are out; munmap lets go of them (Used falls);
   - mlock'd pages stay in (mincore) while the rest goes;
   - swapoff brings everything back (Used 0, the data as it was); the
     device reset. Bad calls refused: swapon twice (EBUSY), a device with no
     header (EINVAL), as a user (EPERM).
   As root. Prints "swaptest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/epoll.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/swap.h>
#include <sys/wait.h>
#include <unistd.h>

#define CG "/tmp/swcg"
#define MB (1UL << 20)
#define PG 4096UL

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("swaptest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static int put(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, text, strlen(text)) == (ssize_t)strlen(text) ? 0 : -1, e = errno;
    close(fd);
    errno = e;
    return r;
}

/* the number after key in a file ("key:" or "key "), or the first number; -1 */
static long get(const char *path, const char *key)
{
    char line[256];
    long v = -1;
    FILE *f = fopen(path, "r");
    size_t n = key ? strlen(key) : 0;
    while (f && v < 0 && fgets(line, sizeof line, f))
        if (!key)
            v = atol(line);
        else if (!strncmp(line, key, n) && (line[n] == ' ' || line[n] == ':'))
            v = atol(line + n + 1);
    if (f)
        fclose(f);
    return v;
}

/* /proc/swaps' Used of /dev/zram0, in kB; -1: not listed */
static long swap_used_kb(void)
{
    char line[256];
    long v = -1;
    FILE *f = fopen("/proc/swaps", "r");
    while (f && fgets(line, sizeof line, f)) {
        char name[128], type[32];
        long size, used;
        int prio;
        if (sscanf(line, "%127s %31s %ld %ld %d", name, type, &size, &used, &prio) == 5 &&
            !strcmp(name, "/dev/zram0"))
            v = used;
    }
    if (f)
        fclose(f);
    return v;
}

/* page i's contents by kind: text (compresses), zeros, one word, noise */
static void fill(uint8_t *p, unsigned long i, unsigned seed)
{
    switch (i % 8) {
    case 3:
        memset(p, 0, PG);
        break;
    case 5:
        for (unsigned k = 0; k < PG / 8; k++)
            ((uint64_t *)p)[k] = 0x0101010101010101ull * (i & 0xFF) + seed;
        break;
    case 7: {
        uint32_t x = (uint32_t)(i * 2654435761u) ^ seed;
        for (unsigned k = 0; k < PG / 4; k++) {
            x ^= x << 13, x ^= x >> 17, x ^= x << 5;
            ((uint32_t *)p)[k] = x;
        }
        break;
    }
    default:
        memset(p, 0, PG);               /* (each line shorter than its 64 bytes) */
        for (unsigned k = 0; k < PG; k += 64)
            snprintf((char *)p + k, 64, "page %lu seed %u line %u of the swap test, padded......", i, seed, k / 64);
    }
}

static int same(const uint8_t *p, unsigned long i, unsigned seed)
{
    static uint8_t want[PG];
    fill(want, i, seed);
    return !memcmp(p, want, PG);
}

static int said;

static unsigned long count_bad(uint8_t *m, unsigned long pages, unsigned seed)
{
    unsigned long b = 0;
    for (unsigned long i = 0; i < pages; i++)
        if (!same(m + i * PG, i, seed)) {
            if (!b && said++ < 3) {      /* (the first bad page: where and how) */
                static uint8_t want[PG];
                fill(want, i, seed);
                unsigned k = 0;
                while (k < PG && m[i * PG + k] == want[k])
                    k++;
                unsigned z = 0;
                for (unsigned j = 0; j < PG; j++)
                    z += m[i * PG + j] == 0;
                printf("swaptest: FAIL page %lu (kind %lu) differs at %u: %02x %02x %02x %02x, wanted %02x %02x %02x %02x; %u zero bytes\n",
                       i, i % 8, k, m[i * PG + k], m[i * PG + k + 1], m[i * PG + k + 2], m[i * PG + k + 3],
                       want[k], want[k + 1], want[k + 2], want[k + 3], z);
            }
            b++;
        }
    return b;
}

static int write_header(const char *dev, unsigned long pages)
{
    static uint8_t h[PG];
    memset(h, 0, sizeof h);
    uint32_t version = 1, last = (uint32_t)(pages - 1);
    memcpy(h + 1024, &version, 4);
    memcpy(h + 1028, &last, 4);
    memcpy(h + PG - 10, "SWAPSPACE2", 10);
    int fd = open(dev, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, h, PG) == (ssize_t)PG && fsync(fd) == 0 ? 0 : -1;
    close(fd);
    return r;
}

int main(void)
{
    /* the device */
    mkdir("/sys", 0755);
    if (mount("sysfs", "/sys", "sysfs", 0, 0) < 0 && errno != EBUSY)
        check("sysfs mount", 0);
    check("zram0 there", access("/sys/block/zram0/disksize", F_OK) == 0);
    put("/sys/block/zram0/reset", "1");
    check("comp_algorithm lz4", put("/sys/block/zram0/comp_algorithm", "lz4") == 0);
    check("comp_algorithm zstd refused", put("/sys/block/zram0/comp_algorithm", "zstd") < 0 && errno == EINVAL);
    check("disksize", put("/sys/block/zram0/disksize", "256M") == 0);
    check("disksize twice: EBUSY", put("/sys/block/zram0/disksize", "128M") < 0 && errno == EBUSY);
    check("initstate 1", get("/sys/block/zram0/initstate", 0) == 1);
    check("no header: EINVAL", swapon("/dev/zram0", 0) < 0 && errno == EINVAL);
    check("header", write_header("/dev/zram0", 256 * MB / PG) == 0);
    pid_t u = fork();
    if (u == 0) {
        setuid(1000);
        _exit(swapon("/dev/zram0", 0) < 0 && errno == EPERM ? 0 : 1);
    }
    int st;
    waitpid(u, &st, 0);
    check("swapon as a user: EPERM", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    /* systemd watches /proc/swaps by epoll: EPOLLPRI at a change */
    int sfd = open("/proc/swaps", O_RDONLY), ep = epoll_create1(0);
    struct epoll_event ev = { .events = EPOLLPRI }, got;
    check("/proc/swaps in epoll", sfd >= 0 && epoll_ctl(ep, EPOLL_CTL_ADD, sfd, &ev) == 0);
    check("no change yet", epoll_wait(ep, &got, 1, 0) == 0);
    check("swapon", swapon("/dev/zram0", SWAP_FLAG_PREFER | 100) == 0);
    check("swapon told (EPOLLPRI)", epoll_wait(ep, &got, 1, 0) == 1 && (got.events & EPOLLPRI));
    close(ep);
    close(sfd);
    check("swapon twice: EBUSY", swapon("/dev/zram0", 0) < 0 && errno == EBUSY);
    check("in /proc/swaps, nothing used", swap_used_kb() == 0);
    check("meminfo's SwapTotal", get("/proc/meminfo", "SwapTotal") == 256 * 1024 - 4);
    check("written to while swap: refused", write_header("/dev/zram0", 16) < 0);

    /* a cgroup with 32 MiB; its process writes 96 MiB */
    mkdir("/sys/fs/cgroup", 0755);
    mkdir(CG, 0755);
    if (mount("cgroup2", CG, "cgroup2", 0, 0) < 0 && errno != EBUSY)
        check("cgroup2 mount", 0);
    check("+memory", put(CG "/cgroup.subtree_control", "+memory") == 0);
    mkdir(CG "/a", 0755);
    check("memory.max", put(CG "/a/memory.max", "32M") == 0);
    unsigned long pages = 96 * MB / PG;
    int pfd[2];
    pipe(pfd);
    pid_t c = fork();
    if (c == 0) {
        char me[16];
        snprintf(me, sizeof me, "%d", getpid());
        put(CG "/a/cgroup.procs", me);
        uint8_t *m = mmap(0, pages * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (unsigned long i = 0; i < pages; i++)
            fill(m + i * PG, i, 1);
        long used = swap_used_kb();
        unsigned long b1 = count_bad(m, pages, 1);
        unsigned long b2 = count_bad(m, pages, 1);    /* (read twice: in and out again) */
        /* a fork over it: both see it, the child's writes its own */
        pid_t g = fork();
        if (g == 0) {
            unsigned long gb = count_bad(m, pages, 1);
            for (unsigned long i = 0; i < pages; i += 2)
                fill(m + i * PG, i, 2);
            unsigned long gb2 = 0;
            for (unsigned long i = 0; i < pages; i++)
                gb2 += !same(m + i * PG, i, i % 2 ? 1 : 2);
            _exit(gb || gb2 ? 1 : 0);
        }
        int gs;
        waitpid(g, &gs, 0);
        unsigned long b3 = count_bad(m, pages, 1);
        /* mremap: the region moved whole, out pages with it */
        uint8_t *n = mremap(m, pages * PG, pages * PG + PG, MREMAP_MAYMOVE | MREMAP_FIXED,
                            (uint8_t *)m + pages * PG * 2);
        unsigned long b4 = n == MAP_FAILED ? pages : count_bad(n, pages, 1);
        long before = swap_used_kb();
        munmap(n, pages * PG + PG);
        long after = swap_used_kb();
        /* mlock: those pages stay in while others go */
        uint8_t *l = mmap(0, 4 * MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (unsigned long i = 0; i < 4 * MB / PG; i++)
            fill(l + i * PG, i, 3);
        int lr = mlock(l, 4 * MB);
        uint8_t *o = mmap(0, 64 * MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (unsigned long i = 0; i < 64 * MB / PG; i++)
            fill(o + i * PG, i, 4);
        unsigned char vec[4 * MB / PG];
        mincore(l, 4 * MB, vec);
        unsigned long out = 0;
        for (unsigned long i = 0; i < sizeof vec; i++)
            out += !(vec[i] & 1);
        unsigned long b5 = count_bad(l, 4 * MB / PG, 3) + count_bad(o, 64 * MB / PG, 4);
        char r[256];
        snprintf(r, sizeof r, "%ld %lu %lu %d %lu %lu %ld %ld %d %lu %lu\n", used, b1, b2,
                 WIFEXITED(gs) ? WEXITSTATUS(gs) : 99, b3, b4, before, after, lr, out, b5);
        write(pfd[1], r, strlen(r));
        _exit(0);
    }
    close(pfd[1]);
    char r[256] = "";
    ssize_t k = read(pfd[0], r, sizeof r - 1);
    r[k > 0 ? k : 0] = 0;
    waitpid(c, &st, 0);
    check("the cgroup's process lived", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    long used = -1, before = -1, after = -1;
    unsigned long b1 = 1, b2 = 1, b3 = 1, b4 = 1, out = 1, b5 = 1;
    int gs = 99, lr = -1;
    sscanf(r, "%ld %lu %lu %d %lu %lu %ld %ld %d %lu %lu", &used, &b1, &b2, &gs, &b3, &b4, &before, &after, &lr,
           &out, &b5);
    printf("swaptest: %s", r);
    check("pages went out (Used past 48 MiB)", used > 48 * 1024);
    check("all came back as written", b1 == 0);
    check("and again", b2 == 0);
    check("a fork's child read them and wrote its own", gs == 0);
    check("the parent's unchanged after", b3 == 0);
    check("mremap took them along", b4 == 0);
    check("munmap let them go", before > 48 * 1024 && after >= 0 && after < before - 48 * 1024);
    check("mlock", lr == 0);
    check("mlock'd pages stayed in", out == 0);
    check("the rest came back too", b5 == 0);
    check("no kill in the cgroup", get(CG "/a/memory.events", "oom_kill") == 0);
    check("all let go at exit", swap_used_kb() == 0);
    rmdir(CG "/a");

    /* swapoff: what is out comes back */
    unsigned long sp = 48 * MB / PG;
    mkdir(CG "/b", 0755);
    put(CG "/b/memory.max", "16M");
    int q[2], q2[2];
    pipe(q);
    pipe(q2);
    pid_t d = fork();
    if (d == 0) {
        char me[16], x;
        snprintf(me, sizeof me, "%d", getpid());
        put(CG "/b/cgroup.procs", me);
        uint8_t *m = mmap(0, sp * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (unsigned long i = 0; i < sp; i++)
            fill(m + i * PG, i, 5);
        put(CG "/cgroup.procs", me);    /* (out of the limit: swapoff may bring all back) */
        write(q[1], "1", 1);
        read(q2[0], &x, 1);
        _exit(count_bad(m, sp, 5) ? 1 : 0);
    }
    char x;
    read(q[0], &x, 1);
    long u2 = swap_used_kb();
    check("pages out before swapoff", u2 > 16 * 1024);
    check("swapoff", swapoff("/dev/zram0") == 0);
    check("gone from /proc/swaps", swap_used_kb() == -1);
    check("meminfo's SwapTotal 0", get("/proc/meminfo", "SwapTotal") == 0);
    write(q2[1], "1", 1);
    waitpid(d, &st, 0);
    check("its pages as written after swapoff", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    rmdir(CG "/b");
    check("reset", put("/sys/block/zram0/reset", "1") == 0);
    check("initstate 0", get("/sys/block/zram0/initstate", 0) == 0);
    put(CG "/cgroup.subtree_control", "-memory");     /* (as it was, for the tests after) */
    umount(CG);
    printf(bad ? "swaptest: FAIL\n" : "swaptest: ok\n");
    return bad;
}

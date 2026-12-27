/* readcachetest: what read() leaves in the page cache (ticket 0223) is
   always the file's bytes. An ext4 (units.sh's /dtfs.img, copied to a
   tmpfs file, a loop device on it; or the directory named as argument; /tmp
   where there is no such image): files read, written, cut, lengthened, punched, mapped and
   reopened at random, each read compared with a copy kept in memory,
   while a child takes and gives back most of the free memory, so that the
   cache is reclaimed under it. And: a file read shows in Cached, and an
   fsync leaves the pages read() cached alone. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fiemap.h>
#include <linux/fs.h>
#include <linux/loop.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MB (1UL << 20)
#define NF 4
#define FMAX (1500 * 1024)

static int fails;
static void check(const char *what, int ok)
{
    printf("readcachetest: %s %s\n", ok ? "ok  " : "FAIL", what);
    fails += !ok;
}

static uint64_t seed = 88172645463325252ull;
static uint32_t rnd(uint32_t n)
{
    seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17;
    return (uint32_t)(seed >> 20) % n;
}

static long meminfo(const char *key)
{
    char l[128];
    long v = -1;
    FILE *f = fopen("/proc/meminfo", "r");
    while (f && fgets(l, sizeof l, f))
        if (!strncmp(l, key, strlen(key)))
            v = atol(l + strlen(key));
    if (f)
        fclose(f);
    return v;
}

/* the byte of the disk under fd's byte at off (0: not found) */
static uint64_t where(int fd, uint64_t off)
{
    static union { struct fiemap m; char room[sizeof(struct fiemap) + sizeof(struct fiemap_extent)]; } u;
    memset(&u, 0, sizeof u);
    u.m.fm_start = off & ~4095ull;
    u.m.fm_length = 4096;
    u.m.fm_extent_count = 1;
    if (ioctl(fd, FS_IOC_FIEMAP, &u.m) < 0 || u.m.fm_mapped_extents != 1)
        return 0;
    return u.m.fm_extents[0].fe_physical + (off - u.m.fm_extents[0].fe_logical);
}

/* a page of big changed on the disk behind the kernel's back: still so
   after an fsync that had another byte to write? (then put right) */
static int left_alone(int big, uint64_t page, uint64_t other)
{
    int d = open("/tmp/rc/disk", O_RDWR);
    uint64_t at = where(big, page);
    char c = 0;
    int ok = d >= 0 && at && fsync(big) == 0 && pwrite(d, "x", 1, (off_t)at) == 1 &&
             pwrite(big, "K", 1, (off_t)other) == 1 && fsync(big) == 0 && pread(d, &c, 1, (off_t)at) == 1;
    if (ok)
        pwrite(d, "K", 1, (off_t)at);
    close(d);
    return ok ? c == 'x' : -1;
}

static int disk(void)
{
    static char b[MB];
    mkdir("/tmp/rc", 0755);
    mkdir("/tmp/rcm", 0755);
    if (mount("tmpfs", "/tmp/rc", "tmpfs", 0, "size=40m") < 0)
        return -1;
    int in = open("/dtfs.img", O_RDONLY), out = open("/tmp/rc/disk", O_RDWR | O_CREAT | O_TRUNC, 0600);
    ssize_t k;
    if (in < 0 || out < 0)
        return -1;
    while ((k = read(in, b, sizeof b)) > 0)
        if (write(out, b, (size_t)k) != k)
            return -1;
    close(in);
    int ctl = open("/dev/loop-control", O_RDWR), n = ctl >= 0 ? ioctl(ctl, LOOP_CTL_GET_FREE) : -1;
    char dev[32];
    snprintf(dev, sizeof dev, "/dev/loop%d", n);
    int lf = n >= 0 ? open(dev, O_RDWR) : -1;
    if (lf < 0 || ioctl(lf, LOOP_SET_FD, out) < 0)
        return -1;
    close(out);
    return mount(dev, "/tmp/rcm", "ext4", 0, 0);
}

static char model[NF][FMAX], buf[FMAX];
static uint32_t size[NF];

static int differs(int f, uint32_t off, uint32_t n, const char *how)
{
    for (uint32_t i = 0; i < n; i++)
        if (buf[i] != model[f][off + i]) {
            printf("readcachetest: file %d, %s of %u at %u: byte %u is %02x, not %02x\n", f, how, n, off,
                   off + i, (unsigned char)buf[i], (unsigned char)model[f][off + i]);
            return 1;
        }
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    const char *dir = argc > 1 ? argv[1] : access("/dtfs.img", R_OK) ? "/tmp" : "/tmp/rcm";
    int own = !strcmp(dir, "/tmp/rcm");
    if (own) {
        int r = disk();
        check("an ext4 on a loop device", r == 0);
        if (r)
            return 1;
        unlink("/tmp/rcm/big");         /* (room) */
        sync();
    }
    char p[NF][256];
    int fd[NF];
    /* read once, it is cached; and right to the odd last byte */
    snprintf(p[0], sizeof p[0], "%s/keep", dir);
    int big = open(p[0], O_RDWR | O_CREAT, 0644);
    memset(buf, 'K', FMAX);
    check("a file written", big >= 0 && pwrite(big, buf, FMAX, 0) == FMAX && ftruncate(big, FMAX - 5) == 0);
    long c0 = meminfo("Cached:");
    int whole = pread(big, buf, FMAX, 0) == FMAX - 5;
    long c1 = meminfo("Cached:");
    printf("readcachetest: Cached %ld kB, after reading 1500 kB %ld kB\n", c0, c1);
    if (own)                       /* (on Linux its writes cached it) */
        check("what read() read is in the page cache", whole && c1 - c0 >= 1400);
    if (own)
        check("an fsync does not write again what read() cached", left_alone(big, 409600, 700000) == 1);
    char *m = mmap(0, FMAX, PROT_READ, MAP_SHARED, big, 0);
    int tail = m != MAP_FAILED && m[FMAX - 6] == 'K';
    for (int i = FMAX - 5; tail && i % 4096; i++)
        tail = m[i] == 0;
    check("mapped: zeros past the file's end", tail);
    munmap(m, FMAX);
    close(big);
    unlink(p[0]);

    size_t keep = (size_t)meminfo("MemTotal:") / 1024 / 20;    /* (under the 1/16 the cache leaves free) */
    pid_t kid = fork();
    if (!kid)
        for (;;) {
            size_t n = (size_t)meminfo("MemFree:") / 1024;
            n = n > keep + 16 ? (n - keep) * MB : 16 * MB;
            char *a = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (a != MAP_FAILED) {
                for (size_t i = 0; i < n; i += 4096)
                    a[i] = 1;
                munmap(a, n);
            }
            usleep(20000);
        }
    for (int f = 0; f < NF; f++) {
        snprintf(p[f], sizeof p[f], "%s/rc%d", dir, f);
        fd[f] = open(p[f], O_RDWR | O_CREAT | O_TRUNC, 0644);
    }
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    long ops = 0, reads = 0, most = 0, least = 1L << 40;
    int bad = 0;
    do {
        int f = (int)rnd(NF), op = (int)rnd(100);
        uint32_t off = rnd(FMAX), n = rnd(rnd(4) ? 9000 : 200000) + 1;
        if (rnd(3) == 0)
            off &= ~4095u, n = (n + 4095) & ~4095u;
        if (n > FMAX - off)
            n = FMAX - off;
        if (op < 50) {                  /* read */
            uint32_t have = off < size[f] ? size[f] - off : 0;
            if (have > n)
                have = n;
            ssize_t r = pread(fd[f], buf, n, off);
            if (r != (ssize_t)have) {
                printf("readcachetest: read %u at %u of %u: %zd\n", n, off, size[f], r);
                bad = 1;
            } else {
                bad = differs(f, off, have, "a read");
            }
            reads++;
        } else if (op < 78) {           /* write */
            memset(buf, (int)rnd(256), n);
            for (uint32_t i = 0; i < n; i += 512)
                buf[i] = (char)rnd(256);
            ssize_t r = pwrite(fd[f], buf, n, off);
            if (r != (ssize_t)n) {
                printf("readcachetest: write %u at %u: %zd (errno %d)\n", n, off, r, errno);
                bad = 1;
            }
            memcpy(model[f] + off, buf, n);
            if (off + n > size[f])
                size[f] = off + n;
        } else if (op < 86) {           /* cut, or lengthened */
            uint32_t to = rnd(2) ? off : size[f] ? rnd(size[f]) : 0;
            bad = ftruncate(fd[f], to) != 0;
            if (to < size[f])
                memset(model[f] + to, 0, size[f] - to);
            size[f] = to;
        } else if (op < 90) {           /* a hole */
            bad = fallocate(fd[f], FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, off, n) != 0;
            uint32_t end = off + n < size[f] ? off + n : size[f];
            if (off < end)
                memset(model[f] + off, 0, end - off);
        } else if (op < 96 && size[f]) {        /* mapped: read, or written */
            char *a = mmap(0, size[f], PROT_READ | PROT_WRITE, MAP_SHARED, fd[f], 0);
            off %= size[f];
            if (n > size[f] - off)
                n = size[f] - off;
            if (a == MAP_FAILED) {
                bad = 1;
            } else if (op < 93) {
                memcpy(buf, a + off, n);
                bad = differs(f, off, n, "a mapping");
            } else {
                memset(a + off, op, n);
                memset(model[f] + off, op, n);
            }
            munmap(a, size[f]);
        } else {                        /* opened anew */
            close(fd[f]);
            fd[f] = open(p[f], O_RDWR);
            bad = fd[f] < 0;
        }
        if (bad)
            printf("readcachetest: at operation %ld (%d on file %d)\n", ops, op, f);
        if (++ops % 64 == 0) {
            long c = meminfo("Cached:");
            most = c > most ? c : most;
            if (t.tv_sec - t0.tv_sec > 2 && c < least)
                least = c;
        }
        clock_gettime(CLOCK_MONOTONIC, &t);
    } while (!bad && t.tv_sec - t0.tv_sec < 15);
    printf("readcachetest: %ld operations, %ld reads compared\n", ops, reads);
    check("every read the file's bytes, memory taken away meanwhile", !bad && reads > 100);
    printf("readcachetest: Cached from %ld to %ld kB meanwhile\n", least, most);
    if (own)
        check("the cache filled and was taken back", most > 500 && least < most / 2);
    int st, alive = waitpid(kid, &st, WNOHANG) == 0;
    if (own)                            /* (Linux keeps more than this back for itself, and kills it) */
        check("the child that takes memory was not killed", alive);
    kill(kid, SIGKILL);
    if (alive)
        waitpid(kid, &st, 0);
    for (int f = 0; f < NF; f++) {
        close(fd[f]);
        unlink(p[f]);
    }
    if (own)
        check("umount", umount("/tmp/rcm") == 0);
    if (fails)
        return 1;
    printf("readcachetest: ok\n");
    return 0;
}

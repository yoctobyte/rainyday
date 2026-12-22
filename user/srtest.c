/* srtest: a CD/DVD drive (ATAPI on AHCI: /dev/sr0, ticket 0172). Its disc
   (srtest's image, tools: a sparse DVD-size file) holds "SRTEST total=N"
   in block 0 and "SRTEST blk=K" at every 32768th block, zeros else: the
   whole disc read back and checked, an unaligned read, the size and block
   size, writes refused; then ejected (reads fail, an open without
   O_NONBLOCK is ENOMEDIUM), the tray closed and the disc read again. A
   second, empty drive (sr1): ENOMEDIUM. No drive: skipped. */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <signal.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <linux/fs.h>
#include <linux/cdrom.h>

static int fails;
static volatile uint64_t at;            /* (the read's offset: said if a signal ends the test) */

static void on_fault(int sig)
{
    char m[96];
    int k = snprintf(m, sizeof m, "srtest: FAIL signal %d at offset %llu\n", sig, (unsigned long long)at);
    if (write(1, m, (size_t)k) < 0)
        _exit(2);
    _exit(1);
}
#define CHECK(c, ...) do { if (!(c)) { printf("srtest: FAIL line %d: ", __LINE__); printf(__VA_ARGS__); \
                                       printf("\n"); fails++; } } while (0)

static int sysval(const char *path)
{
    char b[32] = { 0 };
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    int n = (int)read(fd, b, sizeof b - 1);
    close(fd);
    return n > 0 ? atoi(b) : -1;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

static int block_ok(const uint8_t *b, uint64_t k, uint64_t total)
{
    char want[64];
    if (k == 0)
        snprintf(want, sizeof want, "SRTEST total=%llu", (unsigned long long)total);
    else if (k % 32768 == 0)
        snprintf(want, sizeof want, "SRTEST blk=%llu", (unsigned long long)k);
    else
        want[0] = 0;
    size_t n = strlen(want);
    if (memcmp(b, want, n))
        return 0;
    for (size_t i = n; i < 2048; i++)
        if (b[i])
            return 0;
    return 1;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);      /* (killed midway: what came so far shown) */
    for (int sg = 1; sg < 32; sg++)
        if (sg != SIGKILL && sg != SIGSTOP && sg != SIGCHLD)
            signal(sg, on_fault);
    if (access("/sys/class", F_OK) != 0) {     /* (the units' busybox may mount nothing) */
        mkdir("/sys", 0755);
        mount("sysfs", "/sys", "sysfs", 0, 0);
    }
    if (access("/dev/sr0", F_OK) != 0) {
        printf("srtest: ok (no drive)\n");
        return 0;
    }
    if (access("/sys/block/sr0", F_OK) != 0) {
        DIR *dd = opendir("/sys/block");
        struct dirent *e;
        printf("srtest: /sys %s, /sys/class %s, /sys/block:", access("/sys", F_OK) ? "missing" : "there",
               access("/sys/class", F_OK) ? "missing" : "there");
        while (dd && (e = readdir(dd)))
            printf(" %s", e->d_name);
        printf("\n");
        if (dd)
            closedir(dd);
    }
    CHECK(sysval("/sys/block/sr0/removable") == 1, "removable");
    CHECK(sysval("/sys/block/sr0/queue/logical_block_size") == 2048, "logical_block_size");
    int fd = open("/dev/sr0", O_RDONLY);
    if (fd < 0) {
        printf("srtest: FAIL open /dev/sr0: %s\n", strerror(errno));
        return 1;
    }
    uint64_t size = 0;
    int ssz = 0;
    CHECK(ioctl(fd, BLKGETSIZE64, &size) == 0 && size % 2048 == 0 && size > 0, "size %llu",
          (unsigned long long)size);
    CHECK(ioctl(fd, BLKSSZGET, &ssz) == 0 && ssz == 2048, "BLKSSZGET %d", ssz);
    CHECK(ioctl(fd, CDROM_GET_CAPABILITY, 0) > 0, "CDROM_GET_CAPABILITY");
    CHECK(ioctl(fd, CDROM_DRIVE_STATUS, CDSL_CURRENT) == CDS_DISC_OK, "drive status: a disc");
    printf("srtest: %llu MiB, reading it whole\n", (unsigned long long)(size >> 20));
    uint64_t total = size / 2048, bad = 0, got = 0;
    static uint8_t buf[1 << 20];
    double t0 = now();
    for (uint64_t off = 0; off < size;) {
        at = off;
        ssize_t n = pread(fd, buf, sizeof buf, (off_t)off);
        if (n <= 0 || n % 2048 || (size_t)n > sizeof buf) {
            printf("srtest: FAIL read at %llu: %zd %s\n", (unsigned long long)off, n, strerror(errno));
            fails++;
            break;
        }
        for (ssize_t i = 0; i < n; i += 2048)
            bad += !block_ok(buf + i, (off + (uint64_t)i) / 2048, total);
        off += (uint64_t)n;
        got += (uint64_t)n;
        if (got % (1024ull << 20) == 0)
            printf("srtest: %llu MiB read, %.1f s\n", (unsigned long long)(got >> 20), now() - t0);
    }
    double took = now() - t0;
    CHECK(got == size && bad == 0, "the whole disc: %llu of %llu bytes, %llu blocks wrong", (unsigned long long)got,
          (unsigned long long)size, (unsigned long long)bad);
    /* unaligned: 1536 bytes into block 32767, 4096 bytes: its end, then block 32768's stamp */
    if (total > 32769) {
        ssize_t n = pread(fd, buf, 4096, (off_t)32767 * 2048 + 1536);
        CHECK(n == 4096 && !buf[0] && !memcmp(buf + 512, "SRTEST blk=32768", 16), "an unaligned read: %zd", n);
    }
    CHECK(write(fd, buf, 2048) < 0, "a write refused");
    int rw = open("/dev/sr0", O_RDWR);
    CHECK(rw < 0 || write(rw, buf, 2048) < 0, "a write through O_RDWR refused");
    if (rw >= 0)
        close(rw);
    printf("srtest: read whole and checked; now the eject\n");
    /* the eject */
    CHECK(ioctl(fd, CDROMEJECT, 0) == 0, "CDROMEJECT: %s", strerror(errno));
    int st = ioctl(fd, CDROM_DRIVE_STATUS, CDSL_CURRENT);
    CHECK(st == CDS_TRAY_OPEN || st == CDS_NO_DISC, "status after the eject: %d", st);
    ssize_t n = pread(fd, buf, 2048, 0);
    CHECK(n <= 0, "a read after the eject: %zd", n);
    int f2 = open("/dev/sr0", O_RDONLY);
    CHECK(f2 < 0 && errno == ENOMEDIUM, "open without a disc: %d %s", f2, strerror(errno));
    if (f2 >= 0)
        close(f2);
    f2 = open("/dev/sr0", O_RDONLY | O_NONBLOCK);
    CHECK(f2 >= 0, "open O_NONBLOCK without a disc: %s", strerror(errno));
    if (f2 >= 0) {
        uint64_t z = 1;
        CHECK(ioctl(f2, BLKGETSIZE64, &z) == 0 && z == 0, "size without a disc: %llu", (unsigned long long)z);
        close(f2);
    }
    printf("srtest: ejected; now the tray closed\n");
    /* the tray closed: the disc again */
    CHECK(ioctl(fd, CDROMCLOSETRAY, 0) == 0, "CDROMCLOSETRAY: %s", strerror(errno));
    f2 = open("/dev/sr0", O_RDONLY);
    CHECK(f2 >= 0, "open after closing the tray: %s", strerror(errno));
    if (f2 >= 0) {
        uint64_t s2 = 0;
        CHECK(ioctl(f2, BLKGETSIZE64, &s2) == 0 && s2 == size, "size again: %llu", (unsigned long long)s2);
        n = pread(f2, buf, 2048, (off_t)(total / 32768 * 32768) * 2048);
        CHECK(n == 2048 && block_ok(buf, total / 32768 * 32768, total), "the last stamp read again: %zd", n);
        close(f2);
    }
    close(fd);
    printf("srtest: the disc back; now the empty drive\n");
    /* an empty drive */
    if (access("/dev/sr1", F_OK) == 0) {
        f2 = open("/dev/sr1", O_RDONLY);
        CHECK(f2 < 0 && errno == ENOMEDIUM, "sr1, empty: %d %s", f2, strerror(errno));
        f2 = open("/dev/sr1", O_RDONLY | O_NONBLOCK);
        CHECK(f2 >= 0 && ioctl(f2, CDROM_DRIVE_STATUS, CDSL_CURRENT) == CDS_NO_DISC, "sr1: no disc");
        if (f2 >= 0)
            close(f2);
    }
    if (fails)
        printf("srtest: %d checks failed\n", fails);
    else
        printf("srtest: ok (%llu MiB in %.1f s, %.0f MiB/s)\n", (unsigned long long)(size >> 20), took,
               took > 0 ? (double)(size >> 20) / took : 0.0);
    return fails != 0;
}

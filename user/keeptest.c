/* keeptest: devices that come and go leave no kernel memory behind (0167):
   a loop device attached, its partitions scanned, read and dropped, added
   and resized by BLKPG; configured with every block size; a mount refused;
   a TUN made and closed. 100 rounds of each, and the kernel's small blocks
   counted before and after (/proc/meminfo's KmallocSmall; not there, as on
   Linux: only run). Prints "keeptest: ok". Root. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/blkpg.h>
#include <linux/fs.h>
#include <linux/if.h>
#include <linux/if_tun.h>
#include <linux/loop.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#define ROUNDS 100

static int bad, file, nr, parts_seen;
static char dev[32];

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("keeptest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static long small_blocks(void)
{
    static char b[8192];
    int fd = open("/proc/meminfo", O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, b, sizeof b - 1) : 0;
    if (fd >= 0)
        close(fd);
    b[n > 0 ? n : 0] = 0;
    char *p = strstr(b, "KmallocSmall:");
    return p ? atol(p + 13) : -1;
}

/* an MBR with three partitions of 512 KiB */
static void table(void)
{
    unsigned char s[512] = { 0 };
    for (int i = 0; i < 3; i++) {
        unsigned char *e = s + 446 + 16 * i;
        unsigned start = 2048u * (unsigned)(i + 1), len = 1024;
        e[4] = 0x83;
        for (int k = 0; k < 4; k++)
            e[8 + k] = (unsigned char)(start >> (8 * k)), e[12 + k] = (unsigned char)(len >> (8 * k));
    }
    s[510] = 0x55, s[511] = 0xAA;
    check("the partition table", pwrite(file, s, sizeof s, 0) == (ssize_t)sizeof s);
}

static int attached(unsigned flags)
{
    int d = open(dev, O_RDWR);
    struct loop_info64 li;
    memset(&li, 0, sizeof li);
    li.lo_flags = flags;
    check("attached", d >= 0 && ioctl(d, LOOP_SET_FD, file) == 0 && ioctl(d, LOOP_SET_STATUS64, &li) == 0);
    return d;
}

static void detach(int d)
{
    check("detached", ioctl(d, LOOP_CLR_FD, 0) == 0);
    close(d);
}

static void plain(void)
{
    detach(attached(0));
}

static void scanned(void)
{
    int d = attached(LO_FLAGS_PARTSCAN);
    char p[96], b[64];
    for (int k = 1; k <= 3; k++) {
        snprintf(p, sizeof p, "/sys/block/loop%d/loop%dp%d/size", nr, nr, k);
        int f = open(p, O_RDONLY);
        if (f >= 0) {
            parts_seen += read(f, b, sizeof b) > 0;
            close(f);
        }
    }
    check("scanned again", ioctl(d, BLKRRPART, 0) == 0);
    detach(d);
}

static void by_hand(void)
{
    int d = attached(LO_FLAGS_PARTSCAN);
    struct blkpg_partition pt = { .start = 6 << 20, .length = 1 << 20, .pno = 5 };
    struct blkpg_ioctl_arg a = { BLKPG_ADD_PARTITION, 0, sizeof pt, &pt };
    check("BLKPG: added", ioctl(d, BLKPG, &a) == 0);
    a.op = BLKPG_RESIZE_PARTITION, pt.length = 1 << 19;
    check("BLKPG: resized", ioctl(d, BLKPG, &a) == 0);
    a.op = BLKPG_DEL_PARTITION;
    check("BLKPG: removed", ioctl(d, BLKPG, &a) == 0);
    detach(d);
}

static void configured(void)
{
    static int i;
    int d = open(dev, O_RDWR);
    struct loop_config c;
    memset(&c, 0, sizeof c);
    c.fd = (unsigned)file;
    c.block_size = 512u << (i++ % 4);
    c.info.lo_flags = LO_FLAGS_PARTSCAN;
    check("LOOP_CONFIGURE", d >= 0 && ioctl(d, LOOP_CONFIGURE, &c) == 0);
    detach(d);
}

static void no_mount(void)
{
    int d = attached(0);
    check("a mount of no filesystem refused", mount(dev, "/tmp/keep.d", "ext2", MS_RDONLY, 0) < 0);
    detach(d);
}

static void tunnel(void)
{
    struct ifreq q;
    memset(&q, 0, sizeof q);
    strcpy(q.ifr_name, "keep0");
    q.ifr_flags = IFF_TUN | IFF_NO_PI;
    int f = open("/dev/net/tun", O_RDWR);
    check("a TUN", f >= 0 && ioctl(f, TUNSETIFF, &q) == 0);
    close(f);
}

int main(void)
{
    static const struct { const char *name; void (*f)(void); } t[] = {
        { "attached", plain }, { "partitions scanned", scanned }, { "partitions by hand", by_hand },
        { "configured", configured }, { "a mount refused", no_mount }, { "a TUN", tunnel } };
    int ctl = open("/dev/loop-control", O_RDWR);
    nr = ctl >= 0 ? ioctl(ctl, LOOP_CTL_GET_FREE) : -1;
    snprintf(dev, sizeof dev, "/dev/loop%d", nr);
    mkdir("/tmp/keep.d", 0755);
    file = open("/tmp/keep.img", O_CREAT | O_RDWR | O_TRUNC, 0600);
    check("a loop device and its file", nr >= 0 && file >= 0 && ftruncate(file, 8 << 20) == 0);
    if (bad)
        return 1;
    table();
    for (unsigned k = 0; k < sizeof t / sizeof *t; k++) {
        for (int i = 0; i < 10; i++)
            t[k].f();
        long was = small_blocks();
        for (int i = 0; i < ROUNDS; i++)
            t[k].f();
        long left = small_blocks() - was;
        if (was >= 0)
            printf("keeptest: (%s: %ld blocks left by %d rounds)\n", t[k].name, left, ROUNDS);
        check(t[k].name, was < 0 || left < ROUNDS / 2);
    }
    check("the partitions were there", access("/sys/block", F_OK) < 0 || parts_seen > 0);
    close(file);
    unlink("/tmp/keep.img");
    rmdir("/tmp/keep.d");
    if (!bad)
        printf("keeptest: ok\n");
    return bad;
}

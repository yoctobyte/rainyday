/* Rainyday: a loop device's partitions, as root (ticket 0070: systemd's
   test-reread-partition-table and test-loop-block). A file with an MBR
   of two partitions bound with LO_FLAGS_PARTSCAN shows loopNp1 and
   loopNp2 (259:N*16+M, Linux's extended numbers) with their /sys entries
   (start, size, partition, under the disk's directory, class/block and
   dev/block links, an "add" uevent); p1's bytes are the file's at its
   start. BLKPG removes, adds and resizes one (overlaps and a taken number
   EBUSY, an open one EBUSY); BLKRRPART refuses while one is open and puts
   the table back after; a loop without PARTSCAN has none (BLKRRPART
   EINVAL); LOOP_CLR_FD takes them away. Prints "partscantest: ok".
       partscantest [DIR] (default /tmp) */
#define _GNU_SOURCE
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/blkpg.h>
#include <linux/fs.h>
#include <linux/loop.h>
#include <linux/netlink.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("partscantest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

#define SIZE (8 << 20)

static long sysval(const char *fmt, const char *a, const char *b)
{
    char p[160], t[64];
    snprintf(p, sizeof p, fmt, a, b);
    int fd = open(p, O_RDONLY);
    if (fd < 0)
        return -1;
    long n = read(fd, t, sizeof t - 1);
    close(fd);
    if (n <= 0)
        return -1;
    t[n] = 0;
    return strtol(t, 0, 10);
}

static int exists(const char *p)
{
    struct stat st;
    return lstat(p, &st) == 0;
}

static int pg(int fd, int op, int pno, long long start, long long len)
{
    struct blkpg_partition p;
    memset(&p, 0, sizeof p);
    p.start = start;
    p.length = len;
    p.pno = pno;
    struct blkpg_ioctl_arg a = { .op = op, .datalen = sizeof p, .data = &p };
    return ioctl(fd, BLKPG, &a);
}

static void mbr_entry(uint8_t *mbr, int i, uint32_t lba, uint32_t count)
{
    uint8_t *e = mbr + 446 + 16 * i;
    e[4] = 0x83;
    lba = htole32(lba), count = htole32(count);
    memcpy(e + 8, &lba, 4);
    memcpy(e + 12, &count, 4);
}

/* a uevent naming want, within ms */
static int uevent_seen(int nl, const char *want, int ms)
{
    char buf[2048];
    struct pollfd p = { nl, POLLIN, 0 };
    while (poll(&p, 1, ms) > 0) {
        long n = recv(nl, buf, sizeof buf - 1, MSG_DONTWAIT);
        if (n <= 0)
            break;
        buf[n] = 0;
        if (strcmp(buf, want) == 0)
            return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (geteuid() != 0) {
        printf("partscantest: ok (not root: nothing to try)\n");
        return 0;
    }
    mkdir("/sys", 0755);                /* (the units' busybox has no mount: ours, if not there yet) */
    if (access("/sys/class", F_OK) < 0)
        mount("sysfs", "/sys", "sysfs", 0, 0);
    const char *base = argc > 1 ? argv[1] : "/tmp";
    char file[64], dev[32], p1[40], p2[40], p3[40], path[160];
    snprintf(file, sizeof file, "%s/partscantest.%d", base, getpid());
    int ff = open(file, O_RDWR | O_CREAT | O_TRUNC, 0600);
    check("file", ff >= 0);
    if (ff < 0)
        return 1;
    uint8_t mbr[512];
    memset(mbr, 0, sizeof mbr);
    mbr_entry(mbr, 0, 2048, 4096);
    mbr_entry(mbr, 1, 8192, 2048);
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
    check("mbr", pwrite(ff, mbr, 512, 0) == 512);
    char mark[512];
    memset(mark, 'P', sizeof mark);
    memcpy(mark, "partition one", 13);
    check("mark", pwrite(ff, mark, 512, 2048 * 512) == 512);
    check("size", ftruncate(ff, SIZE) == 0);

    int nl = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
    struct sockaddr_nl sa = { .nl_family = AF_NETLINK, .nl_groups = 1 };
    check("uevent socket", nl >= 0 && bind(nl, (struct sockaddr *)&sa, sizeof sa) == 0);

    int ctl = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
    int nr = ctl >= 0 ? ioctl(ctl, LOOP_CTL_GET_FREE) : -1;
    check("free loop", nr >= 0);
    if (nr < 0)
        return 1;
    snprintf(dev, sizeof dev, "/dev/loop%d", nr);
    snprintf(p1, sizeof p1, "%sp1", dev);
    snprintf(p2, sizeof p2, "%sp2", dev);
    snprintf(p3, sizeof p3, "%sp3", dev);
    const char *n = dev + 5;
    char n1[40], n3[40];
    snprintf(n1, sizeof n1, "%sp1", n);
    snprintf(n3, sizeof n3, "%sp3", n);

    /* without PARTSCAN: none */
    int lf = open(dev, O_RDWR | O_CLOEXEC);
    check("open loop", lf >= 0);
    check("set fd", ioctl(lf, LOOP_SET_FD, ff) == 0);
    check("no p1 without PARTSCAN", !exists(p1));
    errno = 0;
    check("BLKRRPART without PARTSCAN: EINVAL", ioctl(lf, BLKRRPART, 0) < 0 && errno == EINVAL);
    errno = 0;
    check("BLKPG without PARTSCAN: EINVAL", pg(lf, BLKPG_ADD_PARTITION, 1, 1 << 20, 1 << 20) < 0 && errno == EINVAL);
    /* PARTSCAN set later: found then */
    struct loop_info64 li;
    memset(&li, 0, sizeof li);
    check("get status", ioctl(lf, LOOP_GET_STATUS64, &li) == 0);
    check("partscan 0 before", sysval("/sys/block/%s/partscan", n, "") == 0);
    li.lo_flags |= LO_FLAGS_PARTSCAN;
    check("set PARTSCAN", ioctl(lf, LOOP_SET_STATUS64, &li) == 0);
    check("p1 after SET_STATUS64", exists(p1));
    check("partscan 1 after", sysval("/sys/block/%s/partscan", n, "") == 1 &&
                              sysval("/sys/block/%s/loop/partscan", n, "") == 1);
    check("clr fd", ioctl(lf, LOOP_CLR_FD, 0) == 0);
    check("p1 gone with the file", !exists(p1));

    /* LOOP_CONFIGURE with PARTSCAN */
    while (uevent_seen(nl, "", 0))
        ;
    struct loop_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.fd = (uint32_t)ff;
    cfg.info.lo_flags = LO_FLAGS_PARTSCAN;
    check("configure", ioctl(lf, LOOP_CONFIGURE, &cfg) == 0);
    struct stat st;
    check("p1 node", stat(p1, &st) == 0 && S_ISBLK(st.st_mode) && major(st.st_rdev) == 259 &&
                     minor(st.st_rdev) == (unsigned)nr * 16 + 1);
    check("p2 node", stat(p2, &st) == 0 && major(st.st_rdev) == 259 && minor(st.st_rdev) == (unsigned)nr * 16 + 2);
    check("p1 start", sysval("/sys/class/block/%s/start", n1, "") == 2048);
    check("p1 size", sysval("/sys/class/block/%s/size", n1, "") == 4096);
    check("p1 partition", sysval("/sys/class/block/%s/partition", n1, "") == 1);
    check("p1 under the disk", sysval("/sys/block/%s/%s/start", n, n1) == 2048);
    snprintf(path, sizeof path, "/sys/dev/block/259:%d/start", nr * 16 + 1);
    check("dev/block link", sysval("%s%s", path, "") == 2048);
    snprintf(path, sizeof path, "/sys/class/block/%s/subsystem", n1);
    char link[160] = "";
    long ll = readlink(path, link, sizeof link - 1);
    check("subsystem block", ll > 0 && strstr(link, "class/block") != 0);
    char want[160];
    snprintf(want, sizeof want, "add@/devices/virtual/block/%s/%s", n, n1);
    check("add uevent", uevent_seen(nl, want, 1000));
    snprintf(path, sizeof path, "/sys/class/block/%s/uevent", n1);
    int uf = open(path, O_RDONLY);
    char ut[256] = "";
    if (uf >= 0) {
        long k = read(uf, ut, sizeof ut - 1);
        ut[k > 0 ? k : 0] = 0;
        close(uf);
    }
    check("uevent file", strstr(ut, "DEVTYPE=partition") && strstr(ut, "PARTN=1"));

    int pf = open(p1, O_RDWR | O_CLOEXEC);
    char got[512];
    check("p1 reads the file", pf >= 0 && pread(pf, got, 512, 0) == 512 && memcmp(got, mark, 512) == 0);
    uint64_t bytes = 0;
    check("p1 BLKGETSIZE64", ioctl(pf, BLKGETSIZE64, &bytes) == 0 && bytes == 4096 * 512);
    memset(got, 'W', sizeof got);
    check("p1 write", pwrite(pf, got, 512, 512) == 512 && fsync(pf) == 0);
    char back[512];
    check("write reached the file", pread(ff, back, 512, 2049 * 512) == 512 && memcmp(back, got, 512) == 0);
    errno = 0;
    check("p1 past its end", pread(pf, back, 512, 4096 * 512) == 0);

    /* BLKPG */
    errno = 0;
    check("del open p1: EBUSY", pg(lf, BLKPG_DEL_PARTITION, 1, 0, 0) < 0 && errno == EBUSY);
    errno = 0;
    check("BLKRRPART with p1 open: EBUSY", ioctl(lf, BLKRRPART, 0) < 0 && errno == EBUSY);
    check("del p2", pg(lf, BLKPG_DEL_PARTITION, 2, 0, 0) == 0 && !exists(p2));
    errno = 0;
    check("del p2 again: ENXIO", pg(lf, BLKPG_DEL_PARTITION, 2, 0, 0) < 0 && errno == ENXIO);
    errno = 0;
    check("add over p1: EBUSY", pg(lf, BLKPG_ADD_PARTITION, 3, 3000LL * 512, 1LL << 20) < 0 && errno == EBUSY);
    errno = 0;
    check("add as 1: EBUSY", pg(lf, BLKPG_ADD_PARTITION, 1, 12288LL * 512, 1LL << 20) < 0 && errno == EBUSY);
    errno = 0;
    check("add unaligned: EINVAL", pg(lf, BLKPG_ADD_PARTITION, 3, 12288LL * 512 + 1, 1LL << 20) < 0 &&
                                   errno == EINVAL);
    check("add p3", pg(lf, BLKPG_ADD_PARTITION, 3, 12288LL * 512, 1LL << 20) == 0 && exists(p3));
    check("p3 size", sysval("/sys/class/block/%s/size", n3, "") == 2048);
    check("resize p3", pg(lf, BLKPG_RESIZE_PARTITION, 3, 12288LL * 512, 2LL << 20) == 0 &&
                       sysval("/sys/class/block/%s/size", n3, "") == 4096);
    errno = 0;
    check("resize p3 moved: EINVAL", pg(lf, BLKPG_RESIZE_PARTITION, 3, 12800LL * 512, 1LL << 20) < 0 &&
                                     errno == EINVAL);
    errno = 0;
    check("resize p1 over p3: EBUSY", pg(lf, BLKPG_RESIZE_PARTITION, 1, 2048LL * 512, 6LL << 20) < 0 &&
                                      errno == EBUSY);
    errno = 0;
    check("BLKPG on a partition: EINVAL", pg(pf, BLKPG_DEL_PARTITION, 1, 0, 0) < 0 && errno == EINVAL);
    close(pf);

    /* the table again: p3 goes, p2 comes back */
    check("BLKRRPART", ioctl(lf, BLKRRPART, 0) == 0);
    check("after BLKRRPART: p1 p2, no p3", exists(p1) && exists(p2) && !exists(p3));
    snprintf(path, sizeof path, "/sys/class/block/%s", n3);
    check("p3's /sys gone", !exists(path));

    check("clr fd", ioctl(lf, LOOP_CLR_FD, 0) == 0);
    check("partitions gone with the file", !exists(p1) && !exists(p2));

    /* 4096-byte logical blocks: the table's numbers are in them */
    memset(mbr, 0, sizeof mbr);
    mbr_entry(mbr, 0, 256, 512);        /* (sectors 2048..6143, as p1 above) */
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
    check("mbr 4k", pwrite(ff, mbr, 512, 0) == 512);
    memset(&cfg, 0, sizeof cfg);
    cfg.fd = (uint32_t)ff;
    cfg.block_size = 3000;
    errno = 0;
    check("block size 3000: EINVAL", ioctl(lf, LOOP_CONFIGURE, &cfg) < 0 && errno == EINVAL);
    cfg.block_size = 4096;
    cfg.info.lo_flags = LO_FLAGS_PARTSCAN;
    check("configure 4096", ioctl(lf, LOOP_CONFIGURE, &cfg) == 0);
    int ssz = 0;
    check("BLKSSZGET 4096", ioctl(lf, BLKSSZGET, &ssz) == 0 && ssz == 4096);
    check("logical_block_size", sysval("/sys/block/%s/queue/logical_block_size", n, "") == 4096);
    check("4k p1 start", sysval("/sys/class/block/%s/start", n1, "") == 2048);
    check("4k p1 size", sysval("/sys/class/block/%s/size", n1, "") == 4096);
    pf = open(p1, O_RDONLY | O_CLOEXEC);
    check("4k p1 reads the file", pf >= 0 && pread(pf, got, 512, 0) == 512 && memcmp(got, mark, 512) == 0);
    close(pf);
    errno = 0;
    check("BLKPG 4k unaligned: EINVAL", pg(lf, BLKPG_ADD_PARTITION, 3, 12288LL * 512 + 512, 1LL << 20) < 0 &&
                                        errno == EINVAL);
    errno = 0;
    check("set block size with p1: ok", ioctl(lf, LOOP_SET_BLOCK_SIZE, 512) == 0 &&
                                        ioctl(lf, BLKSSZGET, &ssz) == 0 && ssz == 512);
    check("clr fd 4k", ioctl(lf, LOOP_CLR_FD, 0) == 0);
    check("block size reset", ioctl(lf, BLKSSZGET, &ssz) == 0 && ssz == 512);
    close(lf);
    close(ff);
    unlink(file);
    if (!bad)
        printf("partscantest: ok\n");
    return bad;
}

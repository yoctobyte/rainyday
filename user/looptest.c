/* Rainyday: loop devices, as root. A file of known bytes bound to a free
   loop device (LOOP_CTL_GET_FREE, LOOP_CONFIGURE) reads back the same
   through it, from an offset and within a size limit; writes reach the
   file; LOOP_GET_STATUS64 tells what it is bound to; a bound device is
   busy, a free one has no status (ENXIO); bound to a read-only file it
   is read-only; with LO_FLAGS_AUTOCLEAR it lets go at its last close;
   LOOP_SET_FD and LOOP_CLR_FD the old way (cleared while held: at the
   last close). Prints "looptest: ok".
       looptest [DIR] (default /tmp) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/loop.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static int bad;

/* /sys/block/loopN/loop/WHAT as a number; -1: not to be read, -2: no /sys here */
static long sysval(const char *dev, const char *what)
{
    char p[96], b[32];
    snprintf(p, sizeof p, "/sys/block/%s/loop", dev + 5);
    if (access(p, F_OK) < 0)
        return -2;
    snprintf(p, sizeof p, "/sys/block/%s/loop/%s", dev + 5, what);
    int f = open(p, O_RDONLY);
    long n = f < 0 ? -1 : (long)read(f, b, sizeof b - 1);
    if (f >= 0)
        close(f);
    if (n <= 0)
        return -1;
    b[n] = 0;
    return strtol(b, 0, 10);
}
static int sysis(const char *dev, const char *what, long v)
{
    long g = sysval(dev, what);
    return g == v || g == -2;
}

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("looptest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

#define SIZE (256 * 1024)

/* the loop device the control device names free, opened */
static int free_loop(char *name, size_t n, int mode)
{
    int ctl = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
    if (ctl < 0)
        return -1;
    int nr = ioctl(ctl, LOOP_CTL_GET_FREE);
    close(ctl);
    if (nr < 0)
        return -1;
    snprintf(name, n, "/dev/loop%d", nr);
    return open(name, mode | O_CLOEXEC);
}

int main(int argc, char **argv)
{
    if (geteuid() != 0) {
        printf("looptest: ok (not root: nothing to try)\n");
        return 0;
    }
    const char *base = argc > 1 ? argv[1] : "/tmp";
    char file[48], dev[64];
    snprintf(file, sizeof file, "%s/looptest.%d", base, getpid());
    uint8_t *data = malloc(SIZE), *got = malloc(SIZE);
    for (int i = 0; i < SIZE; i++)
        data[i] = (uint8_t)(i * 7 + i / 512);
    int ffd = open(file, O_RDWR | O_CREAT | O_TRUNC, 0644);
    check("file", ffd >= 0 && write(ffd, data, SIZE) == SIZE);

    /* LOOP_CONFIGURE: from 4 KiB in, at most 128 KiB, cleared at the last close */
    int lfd = free_loop(dev, sizeof dev, O_RDWR);
    check("a free one", lfd >= 0);
    struct loop_info64 info;
    check("free: no status", ioctl(lfd, LOOP_GET_STATUS64, &info) == -1 && errno == ENXIO);
    struct loop_config c;
    memset(&c, 0, sizeof c);
    c.fd = (uint32_t)ffd;
    c.info.lo_offset = 4096;
    c.info.lo_sizelimit = 128 * 1024;
    c.info.lo_flags = LO_FLAGS_AUTOCLEAR;
    snprintf((char *)c.info.lo_file_name, sizeof c.info.lo_file_name, "%s", file);
    check("configure", ioctl(lfd, LOOP_CONFIGURE, &c) == 0);
    check("bound: busy", ioctl(lfd, LOOP_SET_FD, ffd) == -1 && errno == EBUSY);
    uint64_t size = 0;
    check("size", ioctl(lfd, BLKGETSIZE64, &size) == 0 && size == 128 * 1024);
    check("read", pread(lfd, got, 128 * 1024, 0) == 128 * 1024 && memcmp(got, data + 4096, 128 * 1024) == 0);
    check("past the limit", pread(lfd, got, 512, 128 * 1024) == 0);
    memset(got, 0xAB, 512);
    check("write", pwrite(lfd, got, 512, 1024) == 512 && fsync(lfd) == 0);
    uint8_t back[512];
    check("written to the file", pread(ffd, back, 512, 4096 + 1024) == 512 && back[0] == 0xAB && back[511] == 0xAB);
    memset(&info, 0, sizeof info);
    struct stat st;
    check("status", ioctl(lfd, LOOP_GET_STATUS64, &info) == 0 && fstat(ffd, &st) == 0 &&
                    info.lo_offset == 4096 && info.lo_sizelimit == 128 * 1024 &&
                    (info.lo_flags & LO_FLAGS_AUTOCLEAR) && info.lo_inode == st.st_ino &&
                    strcmp((char *)info.lo_file_name, file) == 0);
    /* the first status call: its size and places are the CPU's own */
    struct { struct loop_info i; uint8_t past[16]; } o;
    memset(&o, 0x5A, sizeof o);
    int whole = ioctl(lfd, LOOP_GET_STATUS, &o.i) == 0;
    for (int i = 0; i < 16; i++)
        whole = whole && o.past[i] == 0x5A;
    check("the first status", whole && o.i.lo_offset == 4096 && (o.i.lo_flags & LO_FLAGS_AUTOCLEAR) &&
                              o.i.lo_inode == (unsigned long)st.st_ino && strncmp(o.i.lo_name, file, LO_NAME_SIZE - 1) == 0);
    memset(&o.i, 0, sizeof o.i);
    o.i.lo_offset = 4096, o.i.lo_flags = LO_FLAGS_AUTOCLEAR;
    check("the first status, set", ioctl(lfd, LOOP_SET_STATUS, &o.i) == 0 && ioctl(lfd, LOOP_GET_STATUS64, &info) == 0 &&
                                   info.lo_flags == LO_FLAGS_AUTOCLEAR && info.lo_offset == 4096);
    check("sysfs: autoclear, offset, sizelimit, dio", sysis(dev, "autoclear", 1) && sysis(dev, "offset", 4096) &&
                    sysis(dev, "sizelimit", 128 * 1024) && sysis(dev, "dio", 0));
    int again = open(dev, O_RDONLY);
    close(lfd);
    check("held by another descriptor", ioctl(again, LOOP_GET_STATUS64, &info) == 0);
    close(again);
    lfd = open(dev, O_RDONLY);
    check("cleared at the last close", lfd >= 0 && ioctl(lfd, LOOP_GET_STATUS64, &info) == -1 && errno == ENXIO);
    close(lfd);

    /* the old way: LOOP_SET_FD on a read-only file, LOOP_CLR_FD */
    int rfd = open(file, O_RDONLY);
    lfd = free_loop(dev, sizeof dev, O_RDWR);
    check("set fd", lfd >= 0 && ioctl(lfd, LOOP_SET_FD, rfd) == 0);
    int ro = 0;
    check("read-only", ioctl(lfd, BLKROGET, &ro) == 0 && ro == 1);
    check("whole file", ioctl(lfd, BLKGETSIZE64, &size) == 0 && size == SIZE);
    check("no writing", pwrite(lfd, got, 512, 0) == -1 && (errno == EPERM || errno == EROFS || errno == EBADF));
    check("clear", ioctl(lfd, LOOP_CLR_FD, 0) == 0);
    check("cleared", ioctl(lfd, LOOP_GET_STATUS64, &info) == -1 && errno == ENXIO);
    check("clear again", ioctl(lfd, LOOP_CLR_FD, 0) == -1 && errno == ENXIO);
    /* LOOP_CLR_FD while another holds it (a FUSE server not yet gone
       after its umount): as Linux, done, but at the last close
       (LO_FLAGS_AUTOCLEAR set) */
    check("set fd 2", ioctl(lfd, LOOP_SET_FD, rfd) == 0);
    int other = open(dev, O_RDONLY);
    check("clear while held: ok", other >= 0 && ioctl(lfd, LOOP_CLR_FD, 0) == 0);
    check("still bound, autoclear", ioctl(lfd, LOOP_GET_STATUS64, &info) == 0 && (info.lo_flags & LO_FLAGS_AUTOCLEAR));
    close(lfd);
    check("sysfs: autoclear", sysis(dev, "autoclear", 1));
    check("still bound while the other holds it", ioctl(other, LOOP_GET_STATUS64, &info) == 0);
    close(other);
    lfd = open(dev, O_RDONLY);
    check("sysfs: nothing once unbound", sysis(dev, "autoclear", -1) && sysis(dev, "offset", -1));
    check("gone at the last close", lfd >= 0 && ioctl(lfd, LOOP_GET_STATUS64, &info) == -1 && errno == ENXIO);
    close(lfd);
    close(rfd);

    /* a loop over a block device (losetup -o on a disk; ticket 0126): a
       loop on the file, a second on that from 8 KiB in; read and written
       through; the first bound over the second refused (a cycle) */
    {
        char n1[32], n2[32];
        int a = free_loop(n1, sizeof n1, O_RDWR);
        check("over a device: the first", a >= 0 && ioctl(a, LOOP_SET_FD, ffd) == 0);
        int b = free_loop(n2, sizeof n2, O_RDWR);
        struct loop_config c2;
        memset(&c2, 0, sizeof c2);
        c2.fd = (unsigned)a;
        c2.info.lo_offset = 8192;
        check("over a device: configure", b >= 0 && ioctl(b, LOOP_CONFIGURE, &c2) == 0);
        uint64_t sz = 0;
        check("over a device: size", ioctl(b, BLKGETSIZE64, &sz) == 0 && sz == SIZE - 8192);
        check("over a device: read", pread(b, got, 4096, 0) == 4096 && memcmp(got, data + 8192, 4096) == 0);
        memset(got, 0xCD, 512);
        check("over a device: write", pwrite(b, got, 512, 512) == 512 && fsync(b) == 0 && fsync(a) == 0);
        check("over a device: in the file", pread(ffd, back, 512, 8192 + 512) == 512 && back[0] == 0xCD && back[511] == 0xCD);
        ioctl(b, LOOP_CLR_FD, 0);
        close(b);
        ioctl(a, LOOP_CLR_FD, 0);
        close(a);
        /* the cycle: x over a file, y over x, then x rebound over y */
        int x = free_loop(n1, sizeof n1, O_RDWR);
        check("cycle: x", x >= 0 && ioctl(x, LOOP_SET_FD, ffd) == 0);
        int y = free_loop(n2, sizeof n2, O_RDWR);
        check("cycle: y over x", y >= 0 && ioctl(y, LOOP_SET_FD, x) == 0);
        check("cycle: x cleared", ioctl(x, LOOP_CLR_FD, 0) == 0);
        check("cycle: x over y refused", ioctl(x, LOOP_SET_FD, y) == -1 && errno == EINVAL);
        check("cycle: x over itself refused", ioctl(x, LOOP_SET_FD, x) == -1 && errno == EINVAL);
        ioctl(y, LOOP_CLR_FD, 0);
        close(y);
        ioctl(x, LOOP_CLR_FD, 0);
        close(x);
    }
    close(ffd);
    unlink(file);
    if (!bad)
        printf("looptest: ok\n");
    return bad;
}

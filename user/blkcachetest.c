/* Rainyday: a block device file's small I/O through the block cache
   (blkdev_file_rw). On a loop device over a file in DIR: small writes at
   odd offsets and sizes, large ones (around the cache) among them, and
   O_DIRECT reads; every read, cached or not, gives what a model in
   memory says. The writes reach the backing file by fsync, and by the
   last close without one; small writes are kept back until then
   (the backing file still old: the cache is in use). Prints
   "blkcachetest: ok".
       blkcachetest [DIR] (default /tmp) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/loop.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define SIZE (4 << 20)

static int bad;
static uint8_t model[SIZE], got[SIZE];

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("blkcachetest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static uint32_t rnd = 12345;
static uint32_t next(void)
{
    rnd = rnd * 1103515245 + 12345;
    return rnd >> 8;
}

static int same_file(const char *path, const char *what)
{
    int fd = open(path, O_RDONLY);
    int ok = fd >= 0 && pread(fd, got, SIZE, 0) == SIZE && memcmp(got, model, SIZE) == 0;
    if (fd >= 0)
        close(fd);
    check(what, ok);
    return ok;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "/tmp";
    char path[256], dev[32];
    snprintf(path, sizeof path, "%s/blkcache.img", dir);
    int bf = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    for (int i = 0; i < SIZE; i++)
        model[i] = (uint8_t)(i * 7);
    check("backing file", bf >= 0 && pwrite(bf, model, SIZE, 0) == SIZE);
    close(bf);
    int ctl = open("/dev/loop-control", O_RDWR);
    int n = ioctl(ctl, LOOP_CTL_GET_FREE);
    snprintf(dev, sizeof dev, "/dev/loop%d", n);
    int lf = open(dev, O_RDWR), back = open(path, O_RDWR);
    check("bind", n >= 0 && lf >= 0 && back >= 0 && ioctl(lf, LOOP_SET_FD, back) == 0);
    close(back);
    int fd = open(dev, O_RDWR), dfd = open(dev, O_RDONLY | O_DIRECT);
    check("open", fd >= 0 && dfd >= 0);

    /* small writes: kept back, so the file is still the old one */
    for (int i = 0; i < 64; i++) {
        uint32_t len = 1 + next() % 9000, off = next() % (SIZE - len);
        for (uint32_t k = 0; k < len; k++)
            model[off + k] = (uint8_t)next();
        check("small write", pwrite(fd, model + off, len, off) == (ssize_t)len);
    }
    {
        static uint8_t old[SIZE];
        int f2 = open(path, O_RDONLY);
        check("file read", f2 >= 0 && pread(f2, old, SIZE, 0) == SIZE);
        close(f2);
        check("small writes kept back before fsync", memcmp(old, model, SIZE) != 0);
    }
    /* reads of every size see them */
    for (int i = 0; i < 200; i++) {
        uint32_t len = 1 + next() % (i % 3 ? 5000 : 200000), off = next() % (SIZE - len);
        memset(got, 0, len);
        check("read", pread(fd, got, len, off) == (ssize_t)len && memcmp(got, model + off, len) == 0);
    }
    /* large writes among small ones, and O_DIRECT reads of whole sectors */
    for (int i = 0; i < 100; i++) {
        uint32_t len = i % 4 == 0 ? 65536 + next() % 300000 : 1 + next() % 6000;
        uint32_t off = next() % (SIZE - len);
        for (uint32_t k = 0; k < len; k++)
            model[off + k] = (uint8_t)next();
        check("write", pwrite(fd, model + off, len, off) == (ssize_t)len);
        uint32_t ro = (next() % (SIZE / 512 - 64)) * 512, rl = 512 * (1 + next() % 63);
        check("direct read", pread(dfd, got, rl, ro) == (ssize_t)rl && memcmp(got, model + ro, rl) == 0);
        uint32_t so = next() % (SIZE - 3000);
        check("cached read", pread(fd, got, 3000, so) == 3000 && memcmp(got, model + so, 3000) == 0);
    }
    check("whole read", pread(fd, got, SIZE, 0) == SIZE && memcmp(got, model, SIZE) == 0);
    check("fsync", fsync(fd) == 0);
    same_file(path, "the file after fsync");

    /* small writes, then the last close without fsync: out too */
    for (int i = 0; i < 32; i++) {
        uint32_t len = 1 + next() % 3000, off = next() % (SIZE - len);
        for (uint32_t k = 0; k < len; k++)
            model[off + k] = (uint8_t)next();
        check("small write 2", pwrite(fd, model + off, len, off) == (ssize_t)len);
    }
    close(dfd);
    close(fd);
    same_file(path, "the file after close");

    ioctl(lf, LOOP_CLR_FD, 0);
    close(lf);
    close(ctl);
    unlink(path);
    if (!bad)
        printf("blkcachetest: ok\n");
    return bad;
}

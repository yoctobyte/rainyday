/* Rainyday: network block devices, as root. A thread serves an 8 MiB image
   from memory over a socketpair to /dev/nbd0 (NBD_SET_BLKSIZE,
   NBD_SET_SIZE_BLOCKS, NBD_SET_SOCK, NBD_DO_IT in another thread): its
   size shows, its MBR partition appears as nbd0p1, reads give the image's
   bytes, writes reach the image (after fsync), NBD_DISCONNECT ends it (the
   server sees NBD_CMD_DISC, NBD_DO_IT returns, the disk is empty and the
   partition gone). Then again on the same device with a server that dies:
   reading fails with EIO and NBD_DO_IT returns. Prints "nbdtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/nbd.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define IMG (8u << 20)

static int bad;
static uint8_t *img;
static int srv_fd, saw_disc;
static int flushes, flush_err;       /* NBD_CMD_FLUSH seen; what it is answered */
static uint64_t die_at = ~0ull;      /* the server dies at a request for this offset */

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("nbdtest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static int full(int fd, void *b, size_t n, int wr)
{
    for (size_t k = 0; k < n;) {
        ssize_t r = wr ? write(fd, (char *)b + k, n - k) : read(fd, (char *)b + k, n - k);
        if (r <= 0)
            return -1;
        k += (size_t)r;
    }
    return 0;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static void *server(void *arg)
{
    (void)arg;
    uint8_t q[28], rep[16];
    for (;;) {
        if (full(srv_fd, q, 28, 0) < 0)
            break;
        uint32_t type = be32(q + 4), len = be32(q + 24);
        uint64_t from = (uint64_t)be32(q + 16) << 32 | be32(q + 20);
        if (from == die_at)
            break;
        if (be32(q) != NBD_REQUEST_MAGIC) {
            printf("nbdtest: FAIL request magic %#x\n", be32(q));
            bad = 1;
            break;
        }
        if (type == NBD_CMD_DISC) {
            saw_disc = 1;
            break;
        }
        uint32_t err = from + len > IMG ? EINVAL : 0;
        if (type == NBD_CMD_FLUSH) {
            flushes++;
            err = (uint32_t)flush_err;
        }
        if (type == NBD_CMD_WRITE && full(srv_fd, err ? malloc(len) : img + from, len, 0) < 0)
            break;
        memset(rep, 0, sizeof rep);
        rep[0] = 0x67, rep[1] = 0x44, rep[2] = 0x66, rep[3] = 0x98;
        rep[7] = (uint8_t)err;
        memcpy(rep + 8, q + 8, 8);
        if (full(srv_fd, rep, 16, 1) < 0)
            break;
        if (type == NBD_CMD_READ && !err && full(srv_fd, img + from, len, 1) < 0)
            break;
    }
    close(srv_fd);
    return 0;
}

static int nbd_fd;
static long doit_ret = -99;

static void *doit(void *arg)
{
    (void)arg;
    doit_ret = ioctl(nbd_fd, NBD_DO_IT);
    return 0;
}

static int wait_for(const char *path, int there)
{
    struct stat st;
    for (int i = 0; i < 200; i++) {
        if ((stat(path, &st) == 0) == there)
            return 1;
        struct timespec t = { 0, 10000000 };
        nanosleep(&t, 0);
    }
    return 0;
}

static uint64_t size_of(const char *path)
{
    uint64_t s = ~0ull;
    int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        if (ioctl(fd, BLKGETSIZE64, &s) < 0)
            s = ~0ull;
        close(fd);
    }
    return s;
}

/* bind and serve; 0 on success */
static int start(pthread_t *ts, pthread_t *td)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
        return -1;
    srv_fd = sv[1];
    check("NBD_SET_BLKSIZE", ioctl(nbd_fd, NBD_SET_BLKSIZE, 4096UL) == 0);
    check("NBD_SET_SIZE_BLOCKS", ioctl(nbd_fd, NBD_SET_SIZE_BLOCKS, (unsigned long)(IMG / 4096)) == 0);
    check("NBD_SET_SOCK", ioctl(nbd_fd, NBD_SET_SOCK, (unsigned long)sv[0]) == 0);
    check("a second NBD_SET_SOCK is busy", ioctl(nbd_fd, NBD_SET_SOCK, (unsigned long)sv[0]) < 0 && errno == EBUSY);
    close(sv[0]);                       /* (the kernel holds it) */
    pthread_create(ts, 0, server, 0);
    pthread_create(td, 0, doit, 0);
    return 0;
}

int main(void)
{
    img = malloc(IMG);
    for (uint32_t i = 0; i < IMG; i++)
        img[i] = (uint8_t)(i * 7 + (i >> 9));
    /* an MBR: one partition, sectors 2048..6143 */
    memset(img, 0, 512);
    uint8_t *e = img + 446;
    e[4] = 0x83;
    e[8] = 0x00, e[9] = 0x08;           /* LBA 2048 */
    e[12] = 0x00, e[13] = 0x10;         /* 4096 sectors */
    img[510] = 0x55, img[511] = 0xAA;

    nbd_fd = open("/dev/nbd0", O_RDWR);
    check("open /dev/nbd0", nbd_fd >= 0);
    if (nbd_fd < 0)
        goto out;
    check("an unbound nbd is empty", size_of("/dev/nbd0") == 0);
    pthread_t ts, td;
    start(&ts, &td);
    check("nbd0p1 appears", wait_for("/dev/nbd0p1", 1));
    check("its size", size_of("/dev/nbd0") == IMG);
    check("the partition's size", size_of("/dev/nbd0p1") == 4096 * 512);

    uint8_t *b = malloc(1 << 20);
    int fd = open("/dev/nbd0", O_RDWR);
    check("pread 1 MiB", pread(fd, b, 1 << 20, 3 << 20) == 1 << 20 && memcmp(b, img + (3 << 20), 1 << 20) == 0);
    int pfd = open("/dev/nbd0p1", O_RDONLY);
    check("read through the partition", pfd >= 0 && pread(pfd, b, 4096, 0) == 4096 && memcmp(b, img + 2048 * 512, 4096) == 0);
    close(pfd);
    memset(b, 0xA5, 65536);
    check("pwrite 64 KiB", pwrite(fd, b, 65536, 5 << 20) == 65536);
    check("fsync", fsync(fd) == 0);
    check("the write reached the server", memcmp(img + (5 << 20), b, 65536) == 0);
    check("past the end", pread(fd, b, 512, IMG) == 0);
    /* big requests (up to the disk's 1 MiB), on and off sector edges */
    uint8_t *w = malloc((1 << 20) + 1024), *r = malloc((1 << 20) + 1024);
    for (int i = 0; i < (1 << 20) + 1024; i++)
        w[i] = (uint8_t)(i * 7 + (i >> 9));
    check("pwrite 1 MiB", pwrite(fd, w, 1 << 20, 1 << 20) == 1 << 20);
    check("pwrite 1 MiB + 777 at 4 MiB + 333", pwrite(fd, w + 5, (1 << 20) + 777, (4 << 20) + 333) == (1 << 20) + 777);
    check("fsync", fsync(fd) == 0);
    check("a server that takes no flushes gets none", flushes == 0);
    check("the big writes reached the server",
          memcmp(img + (1 << 20), w, 1 << 20) == 0 && memcmp(img + (4 << 20) + 333, w + 5, (1 << 20) + 777) == 0);
    check("pread 1 MiB + 777 at 4 MiB + 333", pread(fd, r, (1 << 20) + 777, (4 << 20) + 333) == (1 << 20) + 777
          && memcmp(r, w + 5, (1 << 20) + 777) == 0);
    free(w);
    free(r);
    close(fd);

    check("NBD_DISCONNECT", ioctl(nbd_fd, NBD_DISCONNECT) == 0);
    pthread_join(td, 0);
    pthread_join(ts, 0);
    check("NBD_DO_IT returns 0", doit_ret == 0);
    check("the server saw NBD_CMD_DISC", saw_disc);
    check("then it is empty", size_of("/dev/nbd0") == 0);
    check("and its partition gone", wait_for("/dev/nbd0p1", 0));

    /* again, with a server that dies at a read of 6 MiB */
    ioctl(nbd_fd, NBD_CLEAR_SOCK);
    die_at = 6 << 20;
    doit_ret = -99;
    check("NBD_SET_FLAGS", ioctl(nbd_fd, NBD_SET_FLAGS, (unsigned long)(NBD_FLAG_HAS_FLAGS | NBD_FLAG_SEND_FLUSH)) == 0);
    start(&ts, &td);
    check("nbd0p1 again", wait_for("/dev/nbd0p1", 1));
    fd = open("/dev/nbd0", O_RDWR);
    /* this one takes flushes: an fsync sends one after what was written, and says so if it fails */
    check("pwrite, to be flushed", pwrite(fd, b, 4096, 2 << 20) == 4096);
    check("fsync flushes the server's cache", fsync(fd) == 0 && flushes >= 1);
    flush_err = EIO;
    check("pwrite again", pwrite(fd, b, 4096, 2 << 20) == 4096);
    errno = 0;
    check("a flush that fails: fsync says EIO", fsync(fd) < 0 && errno == EIO);
    flush_err = 0;
    errno = 0;
    check("a dead server: EIO", fd >= 0 && pread(fd, b, 4096, 6 << 20) < 0 && errno == EIO);
    if (fd >= 0)
        close(fd);
    pthread_join(ts, 0);
    pthread_join(td, 0);
    check("NBD_DO_IT returns", doit_ret == 0);
    check("empty again", size_of("/dev/nbd0") == 0);
    close(nbd_fd);
out:
    if (!bad)
        printf("nbdtest: ok\n");
    return bad;
}

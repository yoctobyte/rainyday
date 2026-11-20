/* Rainyday: an ext2 file's blocks are not freed under a write that is
   waiting for the disk (ticket 0059). The image (argv[1], ext2 with 1 KiB
   blocks and a /big.bin of 40000 bytes) is served from memory through
   /dev/nbd0 by a thread that holds back one read for a while. Then:
     W  writes 10 bytes into big.bin's sixth block: the block is looked up
        and its contents asked for (a partial write), the read held
     T  meanwhile truncates big.bin to 0, freeing its blocks
     B  meanwhile writes a new file of 'B's until the disk is full, so it
        takes them
   Everything else they need was read before, so nothing of theirs waits
   for the held read. The old kernel let T free the block W had looked up
   and B take it; W's bytes (or the block's old ones, read after B wrote)
   then landed in B's file. Now T waits for W (the inode's lock), and B
   reads back as written. Prints "extrace: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/nbd.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static uint8_t *img;
static size_t img_size;
static int srv_fd, nbd_fd;
static volatile int armed, holding;

static void sleep_ms(int ms)
{
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&t, 0);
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

/* the disk; once armed, the first read waits 1.5 s before its answer */
static void *server(void *arg)
{
    (void)arg;
    uint8_t q[28], rep[16];
    for (;;) {
        if (full(srv_fd, q, 28, 0) < 0)
            break;
        uint32_t type = be32(q + 4), len = be32(q + 24);
        uint64_t from = (uint64_t)be32(q + 16) << 32 | be32(q + 20);
        if (type == NBD_CMD_DISC)
            break;
        uint32_t err = from + len > img_size ? EINVAL : 0;
        if (type == NBD_CMD_WRITE && full(srv_fd, err ? malloc(len) : img + from, len, 0) < 0)
            break;
        if (type == NBD_CMD_READ && armed) {
            armed = 0;
            holding = 1;
            sleep_ms(1500);
            holding = 2;
        }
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

static void *doit(void *arg)
{
    (void)arg;
    ioctl(nbd_fd, NBD_DO_IT);
    return 0;
}

#define FAIL(...) do { printf("extrace: FAIL " __VA_ARGS__); printf(" (errno %d)\n", errno); return 1; } while (0)

int main(int argc, char **argv)
{
    if (argc < 2)
        FAIL("usage: extrace IMAGE");
    int fd = open(argv[1], O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0)
        FAIL("%s", argv[1]);
    img_size = (size_t)st.st_size;
    img = malloc(img_size);
    if (!img || full(fd, img, img_size, 0) < 0)
        FAIL("reading the image");
    close(fd);
    int sv[2];
    nbd_fd = open("/dev/nbd0", O_RDWR);
    if (nbd_fd < 0 || socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
        FAIL("/dev/nbd0");
    srv_fd = sv[1];
    if (ioctl(nbd_fd, NBD_SET_BLKSIZE, 1024UL) < 0 ||
        ioctl(nbd_fd, NBD_SET_SIZE_BLOCKS, (unsigned long)(img_size / 1024)) < 0 ||
        ioctl(nbd_fd, NBD_SET_SOCK, (unsigned long)sv[0]) < 0)
        FAIL("setting up nbd0");
    close(sv[0]);
    pthread_t ts, td;
    pthread_create(&ts, 0, server, 0);
    pthread_create(&td, 0, doit, 0);
    sleep_ms(100);
    mkdir("/mnt", 0755);
    mkdir("/mnt/r", 0755);
    if (mount("/dev/nbd0", "/mnt/r", "ext4", 0, 0) < 0)
        FAIL("mount");
    /* warm what T and B need: big.bin's indirect block (one byte past the
       direct blocks; nothing in order, so nothing read ahead), the inode
       and block bitmaps (a file made, written and removed), the root
       directory. Not big.bin's sixth block: W's read of it is held. */
    char buf[40960];
    int big = open("/mnt/r/big.bin", O_RDWR);
    if (big < 0 || pread(big, buf, 1, 20 * 1024) != 1)
        FAIL("reading big.bin");
    int w = open("/mnt/r/warm", O_CREAT | O_RDWR, 0644);
    if (w < 0 || pwrite(w, buf, 20 * 1024, 0) != 20 * 1024 || fsync(w) < 0 || ftruncate(w, 0) < 0)
        FAIL("warm file");              /* (allocating and freeing: an indirect block too) */
    close(w);
    unlink("/mnt/r/warm");
    memset(buf, 'B', sizeof buf);
    armed = 1;
    pid_t pw = fork();
    if (pw == 0)                        /* W: a partial write, its block read first */
        _exit(pwrite(big, "XXXXXXXXXX", 10, 5 * 1024 + 100) == 10 ? 0 : 1);
    for (int i = 0; i < 200 && holding != 1; i++)
        sleep_ms(5);
    if (holding != 1)
        FAIL("the write's read never came");
    struct statfs f0, f1;
    statfs("/mnt/r", &f0);
    pid_t pt = fork();
    if (pt == 0)                        /* T: big.bin's blocks freed */
        _exit(truncate("/mnt/r/big.bin", 0) == 0 ? 0 : 1);
    sleep_ms(200);
    statfs("/mnt/r", &f1);
    printf("extrace: free blocks %llu, then %llu with T going\n", (unsigned long long)f0.f_bfree,
           (unsigned long long)f1.f_bfree);
    pid_t pb = fork();
    if (pb == 0) {                      /* B: a new file takes the free blocks, all of them */
        int b = open("/mnt/r/b", O_CREAT | O_RDWR, 0644);
        if (b < 0)
            _exit(1);
        for (off_t o = 0; pwrite(b, buf, 1024, o) == 1024; o += 1024)
            ;
        _exit(0);
    }
    int s1, s2, s3;
    int t_held = -1, b_held = -1;       /* (where T and B finished: during the hold, or after) */
    for (int i = 0; i < 600 && (t_held < 0 || b_held < 0); i++) {
        if (t_held < 0 && waitpid(pt, &s2, WNOHANG) == pt)
            t_held = holding == 1;
        if (b_held < 0 && waitpid(pb, &s3, WNOHANG) == pb)
            b_held = holding == 1;
        sleep_ms(5);
    }
    waitpid(pw, &s1, 0);
    printf("extrace: T finished %s the held read, B %s\n", t_held == 1 ? "during" : "after",
               b_held == 1 ? "during" : "after");
    if (s1 || s2 || s3)
        FAIL("a writer failed: W %#x T %#x B %#x", s1, s2, s3);
    char back[1024];
    int b = open("/mnt/r/b", O_RDONLY);
    struct stat bs;
    if (b < 0 || fstat(b, &bs) < 0 || bs.st_size < 1024)
        FAIL("b: not written");
    for (off_t o = 0; o < bs.st_size; o += 1024) {
        if (pread(b, back, 1024, o) != 1024)
            FAIL("reading b at %lld", (long long)o);
        for (int i = 0; i < 1024; i++)
            if (back[i] != 'B')
                FAIL("b's byte %lld is %#x, not 'B': a block freed under the write went to b",
                     (long long)o + i, (unsigned char)back[i]);
    }
    close(b);
    close(big);
    umount("/mnt/r");
    ioctl(nbd_fd, NBD_DISCONNECT);
    printf("extrace: ok\n");
    return 0;
}

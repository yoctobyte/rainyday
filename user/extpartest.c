/* Rainyday: many threads at once in one directory of an ext2 or ext4 whose
   disk is slow (0164: docker compose made two containers at once, and the
   directory just made for one was not there). The disk is an image served
   from memory through /dev/nbd0 by a thread that takes a while for each
   request, so threads meet in the middle of each other's reads and writes.
   Each round starts with nothing cached (mounted anew): 8 threads, each
   makes directories with long names (a directory grows by a block every
   few), finds each at once, writes a file there under one name and renames
   it, removes some; all try to make the same names, of whom one may win;
   another syncs all the while. Mounted again: each name is there or not
   as it was left, the files hold what was written. All removed: as many
   free blocks and inodes as before. As root; needs mke2fs (else it says
   so and passes). The same on Linux. Prints "extpartest: ok". */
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
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <time.h>
#include <unistd.h>

#define T 8                             /* threads */
#define N 24                            /* directories each, a round */
#define ROUNDS 5
#define SIZE (16u << 20)
#define DIR_ "/tmp/extpar"
#define IMG "/tmp/extpar.img"

static uint8_t *img;
static int srv_fd, nbd_fd, bad, round_, won[N];
static volatile int stop;
static pthread_barrier_t gate;

#define FAIL(...) do { int e_ = errno; if (__atomic_fetch_add(&bad, 1, __ATOMIC_SEQ_CST) < 12) { \
    printf("extpartest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); } } while (0)

static void nap_us(long us)
{
    struct timespec t = { us / 1000000, us % 1000000 * 1000 };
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

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void *server(void *arg)
{
    (void)arg;
    uint8_t q[28], rep[16];
    while (full(srv_fd, q, 28, 0) == 0) {
        uint32_t type = be32(q + 4) & 0xFFFF, len = be32(q + 24);
        uint64_t from = (uint64_t)be32(q + 16) << 32 | be32(q + 20);
        if (type == NBD_CMD_DISC || from + len > SIZE)
            break;
        if (type == NBD_CMD_WRITE && full(srv_fd, img + from, len, 0) < 0)
            break;
        nap_us(300);
        memset(rep, 0, sizeof rep);
        rep[0] = 0x67, rep[1] = 0x44, rep[2] = 0x66, rep[3] = 0x98;
        memcpy(rep + 8, q + 8, 8);
        if (full(srv_fd, rep, 16, 1) < 0 || (type == NBD_CMD_READ && full(srv_fd, img + from, len, 1) < 0))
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

static void *syncer(void *arg)
{
    int fd = open(DIR_, O_RDONLY | O_DIRECTORY);
    (void)arg;
    while (!stop) {
        syncfs(fd);
        nap_us(500);
    }
    close(fd);
    return 0;
}

static void name(char *p, size_t n, int r, int t, int i)
{
    snprintf(p, n, DIR_ "/d/%d-%d-%d-0123456789abcdef0123456789abcdef0123456789abcdef0123456789", r, t, i);
}

static int kept(int i) { return i % 3 != 2; }

static void *worker(void *arg)
{
    int t = (int)(long)arg;
    char d[160], a[200], b[200], text[200];
    struct stat st;
    pthread_barrier_wait(&gate);
    for (int i = 0; i < N; i++) {
        name(d, sizeof d, round_, t, i);
        if (mkdir(d, 0755) < 0) {
            FAIL("mkdir, thread %d, the %dth of round %d", t, i, round_);
            continue;
        }
        if (stat(d, &st) < 0)
            FAIL("the directory just made is gone: thread %d, the %dth of round %d", t, i, round_);
        snprintf(a, sizeof a, "%s/tmp", d);
        snprintf(b, sizeof b, "%s/file", d);
        memset(text, 'a' + t, sizeof text);
        int fd = open(a, O_CREAT | O_EXCL | O_WRONLY, 0644);
        if (fd < 0 || write(fd, text, sizeof text) != sizeof text)
            FAIL("a file in it");
        close(fd);
        if (rename(a, b) < 0 || stat(b, &st) < 0 || stat(a, &st) == 0)
            FAIL("renamed");
        if (!kept(i) && (unlink(b) < 0 || rmdir(d) < 0 || stat(d, &st) == 0))
            FAIL("removed");
        snprintf(a, sizeof a, DIR_ "/d/same-%d-%d", round_, i);
        if (mkdir(a, 0755) == 0)
            __atomic_fetch_add(&won[i], 1, __ATOMIC_SEQ_CST);
        else if (errno != EEXIST)
            FAIL("the same name");
    }
    return 0;
}

static void look(int r, int rm)
{
    char d[160], b[200], text[201], want[200];
    struct stat st;
    for (int i = 0; i < N; i++) {
        for (int t = 0; t < T; t++) {
            name(d, sizeof d, r, t, i);
            snprintf(b, sizeof b, "%s/file", d);
            if (!kept(i)) {
                if (stat(d, &st) == 0)
                    FAIL("mounted again: round %d's %d-%d is back", r, t, i);
                continue;
            }
            int fd = open(b, O_RDONLY);
            memset(want, 'a' + t, sizeof want);
            if (fd < 0 || read(fd, text, sizeof text) != sizeof want || memcmp(text, want, sizeof want))
                FAIL("mounted again: round %d's %d-%d", r, t, i);
            close(fd);
            if (rm && (unlink(b) < 0 || rmdir(d) < 0))
                FAIL("removing round %d's %d-%d", r, t, i);
        }
        snprintf(d, sizeof d, DIR_ "/d/same-%d-%d", r, i);
        if (rm ? rmdir(d) : stat(d, &st))
            FAIL("mounted again: round %d's same name %d", r, i);
    }
}

static int run(const char *type, const char *mkfs)
{
    unlink(IMG);
    int fd = open(IMG, O_CREAT | O_RDWR, 0600);
    if (fd < 0 || ftruncate(fd, SIZE) < 0)
        return -1;
    if (system(mkfs)) {
        printf("extpartest: no %s here\n", mkfs);
        close(fd);
        return 0;
    }
    img = mmap(0, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    int sv[2];
    nbd_fd = open("/dev/nbd0", O_RDWR);
    if (img == MAP_FAILED || nbd_fd < 0 || socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
        FAIL("/dev/nbd0");
        return -1;
    }
    srv_fd = sv[1];
    if (ioctl(nbd_fd, NBD_SET_BLKSIZE, 1024UL) < 0 || ioctl(nbd_fd, NBD_SET_SIZE_BLOCKS, (unsigned long)(SIZE / 1024)) < 0 ||
        ioctl(nbd_fd, NBD_SET_SOCK, (unsigned long)sv[0]) < 0) {
        FAIL("setting up nbd0");
        return -1;
    }
    close(sv[0]);
    pthread_t ts, td, th[T], sy;
    pthread_create(&ts, 0, server, 0);
    pthread_create(&td, 0, doit, 0);
    nap_us(100000);
    mkdir(DIR_, 0755);
    struct statfs before, after;
    for (int r = 0; r < ROUNDS && !bad; r++) {
        if (mount("/dev/nbd0", DIR_, type, 0, 0) < 0) {
            FAIL("mount %s", type);
            break;
        }
        if (r == 0) {
            statfs(DIR_, &before);
            mkdir(DIR_ "/d", 0755);
        }
        round_ = r;
        stop = 0;
        memset(won, 0, sizeof won);
        pthread_create(&sy, 0, syncer, 0);
        for (long t = 0; t < T; t++)
            pthread_create(&th[t], 0, worker, (void *)t);
        for (int t = 0; t < T; t++)
            pthread_join(th[t], 0);
        stop = 1;
        pthread_join(sy, 0);
        for (int i = 0; i < N; i++)
            if (won[i] != 1)
                FAIL("the same name made by %d", won[i]);
        if (umount(DIR_) < 0 || mount("/dev/nbd0", DIR_, type, 0, 0) < 0)
            FAIL("mount %s again", type);
        look(r, 0);
        if (umount(DIR_) < 0)
            FAIL("umount");
    }
    if (!bad && mount("/dev/nbd0", DIR_, type, 0, 0) == 0) {
        for (int r = 0; r < ROUNDS; r++)
            look(r, 1);
        if (rmdir(DIR_ "/d") < 0)
            FAIL("rmdir d: not empty");
        statfs(DIR_, &after);
        if (after.f_bfree != before.f_bfree || after.f_ffree != before.f_ffree)
            FAIL("free: %ld blocks %ld inodes, before: %ld %ld", (long)after.f_bfree, (long)after.f_ffree,
                 (long)before.f_bfree, (long)before.f_ffree);
        umount(DIR_);
    }
    if (bad)
        umount2(DIR_, MNT_DETACH);
    ioctl(nbd_fd, NBD_DISCONNECT);
    ioctl(nbd_fd, NBD_CLEAR_SOCK);
    pthread_join(td, 0);
    pthread_join(ts, 0);
    close(nbd_fd);
    munmap(img, SIZE);
    close(fd);
    return 0;
}

int main(int argc, char **argv)
{
    (void)argv;
    setvbuf(stdout, 0, _IOLBF, 0);
    pthread_barrier_init(&gate, 0, T);
    run("ext2", "mke2fs -F " IMG " >/dev/null 2>&1");
    if (access("/sbin/mkfs.ext4", X_OK) == 0 && !bad)
        run("ext4", "/sbin/mkfs.ext4 -q -F " IMG " >/dev/null 2>&1");
    if (argc < 2)                       /* (an argument: kept, for e2fsck) */
        unlink(IMG);
    if (!bad)
        printf("extpartest: ok\n");
    return bad != 0;
}

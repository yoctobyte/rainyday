/* Rainyday: fallocate's modes and MADV_REMOVE, in the directory given (or
   /tmp). A punched hole reads as zeros and its blocks go; the data around
   it stays, at block and page edges and inside one block; many holes in a
   big file (many extents on ext4); ZERO_RANGE where the filesystem has it;
   the flags checked as Linux checks them; MADV_REMOVE through a shared
   mapping. Given a directory, it leaves the file with many holes there
   (falloc.keep), for fsck to look at. Prints "falloctest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/falloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("falloctest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static char byte_at(long i)
{
    return (char)('A' + i % 23);
}

/* [lo, hi) reads as zeros, the rest of [0, n) as written */
static int looks_right(int fd, long n, const long (*holes)[2], int nholes)
{
    static char buf[1 << 21];
    if (pread(fd, buf, (size_t)n, 0) != n)
        return 0;
    for (long i = 0; i < n; i++) {
        int in = 0;
        for (int h = 0; h < nholes; h++)
            in |= i >= holes[h][0] && i < holes[h][1];
        if (buf[i] != (in ? 0 : byte_at(i))) {
            printf("falloctest: byte %ld is %d\n", i, buf[i]);
            return 0;
        }
    }
    return 1;
}

static int fill(const char *path, long n)
{
    static char buf[1 << 21];
    for (long i = 0; i < n; i++)
        buf[i] = byte_at(i);
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || pwrite(fd, buf, (size_t)n, 0) != n)
        return -1;
    fsync(fd);
    return fd;
}

static long blocks(int fd)
{
    struct stat st;
    return fstat(fd, &st) == 0 ? (long)st.st_blocks : -1;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "/tmp";
    char path[256];
    snprintf(path, sizeof path, "%s/falloc.%d", dir, getpid());

    /* holes at page and block edges, and inside a block */
    long n = 65536;
    int fd = fill(path, n);
    check("write", fd >= 0);
    long b0 = blocks(fd);
    check("punch", fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 8192, 16384) == 0);
    struct stat st;
    check("size kept", fstat(fd, &st) == 0 && st.st_size == n);
    check("blocks freed", blocks(fd) <= b0 - 16384 / 512);
    check("small punch", fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 100, 50) == 0);
    check("edge punch", fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 30000, 5000) == 0);
    long holes1[][2] = { { 8192, 24576 }, { 100, 150 }, { 30000, 35000 } };
    check("reads", looks_right(fd, n, holes1, 3));
    check("past the end", fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, n + 4096, 4096) == 0 &&
                          fstat(fd, &st) == 0 && st.st_size == n);
    check("over the end", fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, n - 1000, 8192) == 0 &&
                          fstat(fd, &st) == 0 && st.st_size == n);
    long holes1b[][2] = { { 8192, 24576 }, { 100, 150 }, { 30000, 35000 }, { n - 1000, n } };
    check("reads to the end", looks_right(fd, n, holes1b, 4));
    /* write into a hole again */
    char w[10];
    for (int i = 0; i < 10; i++)
        w[i] = byte_at(10000 + i);
    check("refill", pwrite(fd, w, 10, 10000) == 10);
    long holes1c[][2] = { { 8192, 10000 }, { 10010, 24576 }, { 100, 150 }, { 30000, 35000 }, { n - 1000, n } };
    check("refilled", looks_right(fd, n, holes1c, 5));

    /* the flags */
    errno = 0;
    check("punch needs keep size", fallocate(fd, FALLOC_FL_PUNCH_HOLE, 0, 10) == -1 && errno == EOPNOTSUPP);
    check("punch and zero", fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_ZERO_RANGE | FALLOC_FL_KEEP_SIZE,
                                      0, 10) == -1 && errno == EOPNOTSUPP);
    check("collapse keeps no size", fallocate(fd, FALLOC_FL_COLLAPSE_RANGE | FALLOC_FL_KEEP_SIZE, 0, 4096) == -1 &&
                                    errno == EOPNOTSUPP);
    check("two modes", fallocate(fd, FALLOC_FL_ZERO_RANGE | FALLOC_FL_COLLAPSE_RANGE, 0, 4096) == -1 &&
                       errno == EOPNOTSUPP);
    check("unknown flag", fallocate(fd, 0x8000, 0, 10) == -1 && errno == EOPNOTSUPP);
    check("negative", fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, -1, 10) == -1 && errno == EINVAL);
    check("zero length", fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0, 0) == -1 && errno == EINVAL);
    int ro = open(path, O_RDONLY);
    check("read-only", fallocate(ro, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0, 10) == -1 && errno == EBADF);
    close(ro);
    close(fd);

    /* many holes in a big file */
    char keep[256];
    snprintf(keep, sizeof keep, "%s/falloc.keep", dir);
    n = 2 << 20;
    fd = fill(argc > 1 ? keep : path, n);
    static long many[129][2];          /* (and one more, the wide hole) */
    int k = 0;
    for (long off = 4096; off + 8192 <= n && k < 128; off += 16384, k++) {
        many[k][0] = off;
        many[k][1] = off + 8192;
    }
    int ok = 1;
    for (int i = k - 1; i >= 0; i -= 2)       /* every other one, from the end */
        ok &= fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, many[i][0], 8192) == 0;
    for (int i = k - 2; i >= 0; i -= 2)       /* then the rest */
        ok &= fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, many[i][0], 8192) == 0;
    check("many punches", ok);
    check("many holes read", looks_right(fd, n, (const long (*)[2])many, k));
    fsync(fd);
    /* and one across several of them */
    check("wide punch", fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 100000, 300000) == 0);
    many[k][0] = 100000;
    many[k][1] = 400000;
    check("wide hole reads", looks_right(fd, n, (const long (*)[2])many, k + 1));
    close(fd);

    /* ZERO_RANGE, where there is one */
    n = 65536;
    fd = fill(path, n);
    int zr = fallocate(fd, FALLOC_FL_ZERO_RANGE, 5000, 10000);
    check("zero range", zr == 0 || errno == EOPNOTSUPP);
    if (zr == 0) {
        long z[][2] = { { 5000, 15000 } };
        check("zeroed", looks_right(fd, n, z, 1));
        check("zero range grows", fallocate(fd, FALLOC_FL_ZERO_RANGE, n - 10, 100) == 0 &&
                                  fstat(fd, &st) == 0 && st.st_size == n + 90);
    }
    close(fd);

    /* MADV_REMOVE */
    fd = fill(path, 65536);
    char *m = mmap(0, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check("map", m != MAP_FAILED);
    m[20000] = 'x';
    int mr = madvise(m + 16384, 8192, MADV_REMOVE);
    check("madv_remove", mr == 0);
    check("removed in the mapping", m[16384] == 0 && m[16384 + 8191] == 0 && m[20000] == 0 &&
                                    m[16383] == byte_at(16383) && m[24576] == byte_at(24576));
    char c = 1;
    check("removed in the file", pread(fd, &c, 1, 20000) == 1 && c == 0);
    char *pm = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    check("private refused", madvise(pm, 4096, MADV_REMOVE) == -1 && errno == EACCES);
    munmap(pm, 4096);
    munmap(m, 65536);
    close(fd);

    unlink(path);

    /* a small file punched to its end: no blocks left, the size kept
       (systemd's unlinkat_deallocate; the last page or block is partly
       past the end, and goes too) */
    fd = fill(path, 6);
    check("small file", fd >= 0 && blocks(fd) > 0);
    check("punched to the end", fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0, 4096) == 0);
    check("no blocks left", fstat(fd, &st) == 0 && st.st_blocks == 0 && st.st_size == 6);
    if (st.st_blocks)
        printf("falloctest: %ld blocks left\n", (long)st.st_blocks);
    close(fd);
    unlink(path);
    /* from inside the last block to the end: the data before it stays */
    fd = fill(path, 6000);
    check("tail punched", fd >= 0 && fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 5000, 1000) == 0);
    long tail[][2] = { { 5000, 6000 } };
    check("tail reads", looks_right(fd, 6000, tail, 1));
    close(fd);
    unlink(path);

    /* SEEK_DATA, SEEK_HOLE: a hole of a block, data of two, a hole of two,
       data of one (systemd's copy_bytes with COPY_HOLES); past the end ENXIO */
    fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    struct stat bs;
    fstat(fd, &bs);
    long b = bs.st_blksize < 4096 ? 4096 : bs.st_blksize;
    static char ones[65536];
    memset(ones, 1, sizeof ones);
    check("layout", fd >= 0 && pwrite(fd, ones, 2 * b, b) == 2 * b && pwrite(fd, ones, b, 5 * b) == b && fsync(fd) == 0);
    if (lseek(fd, 0, SEEK_HOLE) == 6 * b) {
        /* a filesystem that does not tell its holes (a FUSE server without lseek, as fuse2fs): Linux's
           generic answer, all of it data */
        printf("falloctest: holes not told here: the whole file data\n");
        check("SEEK_DATA from 0: 0", lseek(fd, 0, SEEK_DATA) == 0);
        check("SEEK_HOLE in data: the end", lseek(fd, b, SEEK_HOLE) == 6 * b);
    } else {
        check("SEEK_DATA from 0", lseek(fd, 0, SEEK_DATA) == b);
        check("SEEK_HOLE in data", lseek(fd, b, SEEK_HOLE) == 3 * b);
        check("SEEK_DATA in a hole", lseek(fd, 3 * b, SEEK_DATA) == 5 * b);
        check("SEEK_HOLE at the last data: the end", lseek(fd, 5 * b, SEEK_HOLE) == 6 * b);
        check("SEEK_HOLE in a hole: there", lseek(fd, 0, SEEK_HOLE) == 0);
    }
    errno = 0;
    check("SEEK_DATA past the end: ENXIO", lseek(fd, 6 * b, SEEK_DATA) == -1 && errno == ENXIO);
    close(fd);
    unlink(path);
    if (!bad)
        printf("falloctest: ok\n");
    return bad;
}

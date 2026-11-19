/* Rainyday: hostile ext2/ext4 images (ticket 0028), as root. Each image
   in DIR (made by tools/ext-hostile.sh) is copied to /tmp, bound to a
   loop device, mounted, walked (every directory listed, every file read
   whole, links read, attributes listed), written to (a new file, an
   append, a truncate, a directory made and removed), and unmounted. The
   name says what must happen:
     ok-*  a sound image: mounts, nothing fails, the files read back right
     m-*   a damaged superblock or root: the mount fails with EUCLEAN
     r-*   a damaged file or directory: it mounts, and at least one
           operation fails with EUCLEAN (none crashes the kernel)
   Then FUZZ copies of ok-fuzz-*.img, each with a few bytes changed at
   random in its metadata (the ranges in NAME.ranges), go the same way;
   for them only "the kernel lives" counts. Prints "exthostile: ok".
       exthostile [DIR [FUZZ [SEED]]]   (default /hostile 300 1) */
#define _GNU_SOURCE
#include <dirent.h>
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
#include <sys/xattr.h>
#include <unistd.h>

#ifndef EUCLEAN
#define EUCLEAN 117
#endif

static int bad;
static int corrupt_seen, other_errors, entries_seen;
static const char *img_name;

static void fail(const char *what)
{
    printf("exthostile: FAIL %s: %s (errno %d)\n", img_name, what, errno);
    fflush(stdout);
    bad = 1;
}

/* an operation failed: EUCLEAN is what a damaged image gives */
static void err_seen(void)
{
    if (errno == EUCLEAN)
        corrupt_seen++;
    else
        other_errors++;
}

static char *buf;
#define BUFSZ (1 << 20)

/* the pattern tools/ext-hostile.sh writes into deep.bin: chunk i at i * 2048 */
static int deep_ok(int fd)
{
    for (int i = 0; i < 350; i += 37) {
        unsigned char c[1024];
        if (pread(fd, c, sizeof c, (off_t)i * 2048) != (ssize_t)sizeof c)
            return 0;
        for (int j = 0; j < 1024; j++)
            if (c[j] != (unsigned char)(i * 7 + j))
                return 0;
    }
    return 1;
}

static void walk(const char *path, int depth)
{
    if (depth > 6 || entries_seen > 3000)
        return;                         /* (a damaged tree may loop) */
    DIR *d = opendir(path);
    if (!d) {
        err_seen();
        return;
    }
    errno = 0;
    struct dirent *e;
    while ((e = readdir(d)) && entries_seen++ < 3000) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        char p[512];
        snprintf(p, sizeof p, "%s/%s", path, e->d_name);
        struct stat st;
        if (lstat(p, &st) < 0) {
            err_seen();
            continue;
        }
        char l[256];
        if (listxattr(p, l, sizeof l) < 0 && errno != ENOTSUP && errno != ERANGE)
            err_seen();
        if (S_ISDIR(st.st_mode)) {
            walk(p, depth + 1);
        } else if (S_ISLNK(st.st_mode)) {
            if (readlink(p, l, sizeof l) < 0)
                err_seen();
        } else if (S_ISREG(st.st_mode)) {
            int fd = open(p, O_RDONLY);
            if (fd < 0) {
                err_seen();
                continue;
            }
            for (off_t off = 0; off < 8 * BUFSZ;) {
                ssize_t n = pread(fd, buf, BUFSZ, off);
                if (n < 0)
                    err_seen();
                if (n <= 0)
                    break;
                off += n;
            }
            close(fd);
        }
    }
    closedir(d);
}

/* writes: the extent and block map code that changes trees */
static void scribble(const char *mnt)
{
    char p[256], q[256];
    snprintf(p, sizeof p, "%s/new.bin", mnt);
    int fd = open(p, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        err_seen();
    } else {
        memset(buf, 0x5A, 64 * 1024);
        for (int i = 0; i < 8; i++)                     /* fragments: several extents */
            if (pwrite(fd, buf, 3000, (off_t)i * 9000) < 0)
                err_seen();
        if (ftruncate(fd, 10000) < 0)
            err_seen();
        close(fd);
        if (unlink(p) < 0)
            err_seen();
    }
    const char *grow[] = { "deep.bin", "big.bin", "hello.txt" };
    for (int k = 0; k < 3; k++) {
        snprintf(p, sizeof p, "%s/%s", mnt, grow[k]);
        fd = open(p, O_RDWR);
        if (fd < 0) {
            if (errno != ENOENT)
                err_seen();
            continue;
        }
        struct stat st;
        if (fstat(fd, &st) == 0) {
            memset(buf, 0xA5, 4096);
            if (pwrite(fd, buf, 4096, st.st_size + 5000) < 0)  /* a hole, then more */
                err_seen();
            if (pwrite(fd, buf, 1000, 1500) < 0)
                err_seen();
            if (ftruncate(fd, st.st_size) < 0)
                err_seen();
            if (k == 0 && fallocate(fd, 3 /* KEEP_SIZE | PUNCH_HOLE */, 4096, 8192) < 0 &&
                errno != EOPNOTSUPP)
                err_seen();
        }
        close(fd);
    }
    snprintf(p, sizeof p, "%s/sub/newdir", mnt);
    if (mkdir(p, 0755) < 0) {
        if (errno != ENOENT)
            err_seen();
    } else {
        snprintf(q, sizeof q, "%s/moved", mnt);
        if (rename(p, q) < 0)
            err_seen();
        else if (rmdir(q) < 0)
            err_seen();
    }
    snprintf(p, sizeof p, "%s/sub/file-7", mnt);
    if (unlink(p) < 0 && errno != ENOENT)
        err_seen();
}

static int free_loop(char *name, size_t n)
{
    int ctl = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
    if (ctl < 0)
        return -1;
    int nr = ioctl(ctl, LOOP_CTL_GET_FREE);
    close(ctl);
    if (nr < 0)
        return -1;
    snprintf(name, n, "/dev/loop%d", nr);
    return open(name, O_RDWR | O_CLOEXEC);
}

/* the image in file: bound, mounted, walked, written, let go. Returns
   the mount's errno (0: it mounted). */
static int try_image(const char *file, int writes, int check_content)
{
    char dev[64];
    const char *mnt = "/mnt/x";
    corrupt_seen = other_errors = entries_seen = 0;
    int ffd = open(file, O_RDWR);
    int lfd = free_loop(dev, sizeof dev);
    if (ffd < 0 || lfd < 0 || ioctl(lfd, LOOP_SET_FD, ffd) < 0) {
        fail("loop device");
        return -1;
    }
    int merr = 0;
    if (mount(dev, mnt, "ext4", 0, 0) < 0) {
        merr = errno;
    } else {
        walk(mnt, 0);
        if (check_content) {
            char p[64];
            snprintf(p, sizeof p, "%s/deep.bin", mnt);
            int fd = open(p, O_RDONLY);
            if (fd < 0 || !deep_ok(fd))
                fail("deep.bin reads back wrong");
            if (fd >= 0)
                close(fd);
        }
        if (writes)
            scribble(mnt);
        if (writes && check_content) {
            walk(mnt, 0);               /* still sound after the writes */
            char p[64];
            snprintf(p, sizeof p, "%s/deep.bin", mnt);
            int fd = open(p, O_RDONLY);
            unsigned char c[1024];
            if (fd < 0 || pread(fd, c, 1024, 0) != 1024 || c[1] != 1 ||
                pread(fd, c, 1024, 4096) != 1024 || c[0] || c[1023])  /* the punched hole */
                fail("deep.bin after the writes");
            if (fd >= 0)
                close(fd);
        }
        if (umount(mnt) < 0)
            fail("umount");
    }
    if (ioctl(lfd, LOOP_CLR_FD, 0) < 0)
        fail("loop clear");
    close(lfd);
    close(ffd);
    return merr;
}

static int copy(const char *from, const char *to)
{
    int a = open(from, O_RDONLY), b = open(to, O_RDWR | O_CREAT | O_TRUNC, 0644);
    ssize_t n;
    int ok = a >= 0 && b >= 0;
    while (ok && (n = read(a, buf, BUFSZ)) > 0)
        ok = write(b, buf, (size_t)n) == n;
    if (a >= 0)
        close(a);
    if (b >= 0)
        close(b);
    return ok ? 0 : -1;
}

static uint64_t rng;
static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 16);
}

/* FUZZ mutated copies of base, the bytes changed inside its ranges */
static void fuzz(const char *dir, const char *base, int count)
{
    char path[256], rpath[256];
    snprintf(path, sizeof path, "%s/%s", dir, base);
    snprintf(rpath, sizeof rpath, "%s/%.*s.ranges", dir, (int)(strlen(base) - 4), base);
    static uint32_t lo[256], len[256];
    int nr = 0;
    FILE *rf = fopen(rpath, "r");
    if (!rf) {
        fail("no ranges");
        return;
    }
    while (nr < 256 && fscanf(rf, "%u %u", &lo[nr], &len[nr]) == 2)
        if (len[nr])
            nr++;
    fclose(rf);
    int fd = open(path, O_RDONLY);
    struct stat st;
    ssize_t size = fd >= 0 && fstat(fd, &st) == 0 ? st.st_size : -1;
    char *orig = size > 0 ? malloc((size_t)size) : 0, *img = size > 0 ? malloc((size_t)size) : 0;
    if (!orig || !img || read(fd, orig, (size_t)size) != size || nr == 0) {
        fail("fuzz base");
        return;
    }
    close(fd);
    int mounted = 0, refused = 0, damaged = 0;
    for (int it = 0; it < count; it++) {
        memcpy(img, orig, (size_t)size);
        int changes = 1 + (int)(rnd() % 8);
        for (int c = 0; c < changes; c++) {
            int r = (int)(rnd() % (uint32_t)nr);
            uint32_t at = lo[r] + rnd() % len[r];
            if (at >= (uint32_t)size)
                continue;
            switch (rnd() % 5) {
            case 0: img[at] ^= (char)(1 << (rnd() % 8)); break;
            case 1: img[at] = (char)rnd(); break;
            case 2: img[at] = (char)0xFF; break;
            case 3: img[at] = 0; break;
            default: img[at] = (char)(img[at] + 1 - (int)(rnd() % 3)); break;
            }
        }
        int ofd = open("/tmp/fuzz.img", O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (ofd < 0 || write(ofd, img, (size_t)size) != size) {
            fail("fuzz copy");
            break;
        }
        close(ofd);
        img_name = base;
        int merr = try_image("/tmp/fuzz.img", 1, 0);
        if (merr == 0)
            mounted++;
        else
            refused++;
        if (corrupt_seen)
            damaged++;
    }
    free(img);
    free(orig);
    printf("exthostile: fuzz %s: %d runs, %d refused at mount, %d mounted (%d of them met damage)\n",
           base, count, refused, mounted, damaged);
}

int main(int argc, char **argv)
{
    if (geteuid() != 0) {
        printf("exthostile: ok (not root: nothing to try)\n");
        return 0;
    }
    const char *dir = argc > 1 ? argv[1] : "/hostile";
    int nfuzz = argc > 2 ? atoi(argv[2]) : 300;
    rng = argc > 3 ? strtoull(argv[3], 0, 0) : 1;
    rng = rng * 0x9E3779B97F4A7C15ull + 1;
    buf = malloc(BUFSZ);
    mkdir("/mnt", 0755);
    mkdir("/mnt/x", 0755);
    DIR *d = opendir(dir);
    if (!d) {
        printf("exthostile: FAIL no %s\n", dir);
        return 1;
    }
    char *names[128];
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < 128) {
        size_t l = strlen(e->d_name);
        if (l > 4 && !strcmp(e->d_name + l - 4, ".img"))
            names[n++] = strdup(e->d_name);
    }
    closedir(d);
    int checked = 0;
    for (int i = 0; i < n; i++) {
        char from[256];
        snprintf(from, sizeof from, "%s/%s", dir, names[i]);
        img_name = names[i];
        if (copy(from, "/tmp/h.img") < 0) {
            fail("copy");
            continue;
        }
        int sound = !strncmp(names[i], "ok-", 3);
        int merr = try_image("/tmp/h.img", 1, sound);
        checked++;
        if (sound) {
            if (merr)
                errno = merr, fail("a sound image did not mount");
            else if (corrupt_seen || other_errors)
                errno = 0, fail("a sound image gave errors");
        } else if (names[i][0] == 'm') {
            if (merr != EUCLEAN)
                errno = merr, fail("mounted (or not with EUCLEAN)");
        } else {
            if (merr)
                errno = merr, fail("did not mount");
            else if (!corrupt_seen)
                errno = 0, fail("no EUCLEAN met");
        }
        if (getenv("VERBOSE"))
            printf("exthostile: %s: mount %d, EUCLEAN %d, other errors %d\n", names[i], merr,
                   corrupt_seen, other_errors);
    }
    for (int i = 0; i < n; i++)
        if (!strncmp(names[i], "ok-fuzz-", 8))
            fuzz(dir, names[i], nfuzz);
    if (checked < 2)
        printf("exthostile: FAIL only %d images\n", checked), bad = 1;
    if (!bad)
        printf("exthostile: ok (%d images, %d fuzzed copies each)\n", checked, nfuzz);
    return bad;
}

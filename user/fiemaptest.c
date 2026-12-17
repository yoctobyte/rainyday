/* Rainyday: FS_IOC_FIEMAP (ticket 0070: systemd's test-fiemap; filefrag).
   In DIR a file of three blocks, a hole, and one block at 1 MiB: written,
   fsync'd, mapped. The extents count without a buffer (fm_extent_count
   0), the first starts at 0, the last at 1 MiB with FIEMAP_EXTENT_LAST,
   nothing is mapped in the hole, a buffer of one extent takes one, an
   unknown flag is EBADR with it handed back; each extent's bytes, read
   from the device itself at its physical offset, are the file's. On a
   filesystem without extents (tmpfs) EOPNOTSUPP. Prints "fiemaptest: ok".
       fiemaptest [DIR] (default /tmp) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fiemap.h>
#include <linux/fs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/vfs.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("fiemaptest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

#define HOLE_AT (1 << 20)

static struct fiemap *map(int fd, uint32_t n, uint32_t flags, int *err)
{
    struct fiemap *m = calloc(1, sizeof *m + n * sizeof(struct fiemap_extent));
    m->fm_start = 0;
    m->fm_length = FIEMAP_MAX_OFFSET;
    m->fm_flags = flags;
    m->fm_extent_count = n;
    *err = ioctl(fd, FS_IOC_FIEMAP, m) < 0 ? errno : 0;
    return m;
}

/* the block device the file's filesystem is on, opened (by /sys/dev/block) */
static int device_of(int fd)
{
    struct stat st;
    if (fstat(fd, &st) < 0)
        return -1;
    char p[96], t[256];
    snprintf(p, sizeof p, "/sys/dev/block/%u:%u/uevent", major(st.st_dev), minor(st.st_dev));
    int u = open(p, O_RDONLY);
    if (u < 0)
        return -1;
    long n = read(u, t, sizeof t - 1);
    close(u);
    if (n <= 0)
        return -1;
    t[n] = 0;
    char *d = strstr(t, "DEVNAME=");
    if (!d)
        return -1;
    d += 8;
    d[strcspn(d, "\n")] = 0;
    snprintf(p, sizeof p, "/dev/%s", d);
    return open(p, O_RDONLY);
}

int main(int argc, char **argv)
{
    const char *base = argc > 1 ? argv[1] : "/tmp";
    char file[96];
    snprintf(file, sizeof file, "%s/fiemaptest.%d", base, getpid());
    int fd = open(file, O_RDWR | O_CREAT | O_TRUNC, 0600);
    check("file", fd >= 0);
    if (fd < 0)
        return 1;
    unlink(file);
    struct statfs sf;
    long bs = fstatfs(fd, &sf) == 0 && sf.f_bsize >= 512 ? (long)sf.f_bsize : 4096;
    char *a = malloc(3 * bs), *b = malloc(bs);
    for (long i = 0; i < 3 * bs; i++)
        a[i] = (char)(i * 13 + 5);
    memset(b, 'Z', bs);
    check("write", pwrite(fd, a, 3 * bs, 0) == 3 * bs && pwrite(fd, b, bs, HOLE_AT) == bs && fsync(fd) == 0);

    int err;
    struct fiemap *m = map(fd, 0, 0, &err);
    if (err == EOPNOTSUPP) {
        printf("fiemaptest: ok (EOPNOTSUPP here: %s has no extents)\n", base);
        return bad;
    }
    check("count", err == 0 && m->fm_mapped_extents >= 2);
    uint32_t n = m->fm_mapped_extents;
    free(m);
    m = map(fd, n + 4, FIEMAP_FLAG_SYNC, &err);
    check("map", err == 0 && m->fm_mapped_extents == n);
    if (err == 0 && n >= 2) {
        struct fiemap_extent *e = m->fm_extents, *l = &e[n - 1];
        check("first at 0", e[0].fe_logical == 0 && e[0].fe_physical != 0);
        check("last at 1 MiB", l->fe_logical == HOLE_AT && l->fe_length == (uint64_t)bs);
        check("last flagged", (l->fe_flags & FIEMAP_EXTENT_LAST) != 0);
        uint64_t covered = 0;
        for (uint32_t i = 0; i < n; i++) {
            check("none in the hole", e[i].fe_logical + e[i].fe_length <= (uint64_t)3 * bs ||
                                      e[i].fe_logical >= HOLE_AT);
            check("LAST only on the last", i == n - 1 || !(e[i].fe_flags & FIEMAP_EXTENT_LAST));
            check("in order", i == 0 || e[i].fe_logical >= e[i - 1].fe_logical + e[i - 1].fe_length);
            covered += e[i].fe_length;
        }
        check("the blocks written", covered == (uint64_t)4 * bs);
        int dev = device_of(fd);
        check("its device", dev >= 0);
        if (dev >= 0) {
            char *got = malloc(3 * bs);
            for (uint32_t i = 0; i < n; i++) {
                uint64_t len = e[i].fe_length;
                if (len > (uint64_t)3 * bs)
                    len = 3 * bs;
                const char *want = e[i].fe_logical >= HOLE_AT ? b : a + e[i].fe_logical;
                check("bytes on the device", pread(dev, got, len, (off_t)e[i].fe_physical) == (ssize_t)len &&
                                             memcmp(got, want, len) == 0);
            }
            close(dev);
            free(got);
        }
    }
    free(m);
    m = map(fd, 1, 0, &err);
    check("one asked, one given", err == 0 && m->fm_mapped_extents == 1 && m->fm_extents[0].fe_logical == 0);
    free(m);
    m = map(fd, 1, 0x40000000, &err);
    check("unknown flag: EBADR", err == EBADR && m->fm_flags == 0x40000000);
    free(m);
    close(fd);
    if (!bad)
        printf("fiemaptest: ok (%u extents)\n", n);
    return bad;
}

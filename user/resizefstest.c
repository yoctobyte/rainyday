/* Online resize (EXT4_IOC_RESIZE_FS, resize2fs's and systemd-growfs's way),
   driven by tools/resizetest.sh: /dev/vda holds an ext2/ext4 smaller than the
   disk, and its file /resize.cfg the steps, one a line: "BLOCKS ERRNO" (the
   size to ask for, in the filesystem's blocks, and the errno expected; 0:
   it grows, to BLOCKS or a little less: a last group too small is left out).
   After each step that grows: statfs says the new size, the file written
   before still reads back, and new files are written into the new room until
   the disk is full (or FILL MiB) and read back. Also: shrinking is EINVAL,
   the same size 0, a user without CAP_SYS_RESOURCE EPERM, a file on another
   filesystem ENOTTY. The host runs e2fsck -fn on the disk afterwards. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/wait.h>
#include <unistd.h>

#define EXT4_IOC_RESIZE_FS 0x40086610UL

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("resizefstest: FAIL " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static void pattern(unsigned char *b, size_t n, unsigned seed, unsigned blk)
{
    for (size_t i = 0; i < n; i++)
        b[i] = (unsigned char)(seed * 131 + blk * 7 + i + (i >> 9) * 29);
}

/* a file of mb MiB; 0 ok, else the errno (ENOSPC: the disk full: what is
   written so far stays, its size cut back to whole MiB) */
static int write_file(const char *path, unsigned seed, int mb, int *done)
{
    static unsigned char buf[1 << 20];
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0)
        return errno;
    *done = 0;
    for (int m = 0; m < mb; m++) {
        pattern(buf, sizeof buf, seed, (unsigned)m);
        ssize_t w = write(fd, buf, sizeof buf);
        if (w != (ssize_t)sizeof buf) {
            int e = w < 0 ? errno : ENOSPC;
            ftruncate(fd, (off_t)*done << 20);
            fsync(fd);
            close(fd);
            return e;
        }
        (*done)++;
    }
    int r = fsync(fd) < 0 ? errno : 0;
    close(fd);
    return r;
}

static int read_file(const char *path, unsigned seed, int mb)
{
    static unsigned char buf[1 << 20], want[1 << 20];
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    int ok = 1;
    for (int m = 0; m < mb && ok; m++) {
        pattern(want, sizeof want, seed, (unsigned)m);
        ok = read(fd, buf, sizeof buf) == (ssize_t)sizeof buf && !memcmp(buf, want, sizeof buf);
    }
    close(fd);
    return ok;
}

static long resize(const char *dir, uint64_t n)
{
    int fd = open(dir, O_RDONLY | O_DIRECTORY);
    if (fd < 0)
        return -errno;
    long r = ioctl(fd, EXT4_IOC_RESIZE_FS, &n);
    r = r < 0 ? -errno : r;
    close(fd);
    return r;
}

int main(void)
{
    mkdir("/mnt", 0755);
    if (mount("/dev/vda", "/mnt", "ext4", 0, 0) < 0 && mount("/dev/vda", "/mnt", "ext2", 0, 0) < 0) {
        printf("resizefstest: FAIL mount /dev/vda: %s\n", strerror(errno));
        return 1;
    }
    FILE *cfg = fopen("/mnt/resize.cfg", "r");
    if (!cfg) {
        printf("resizefstest: FAIL no /mnt/resize.cfg\n");
        return 1;
    }
    int fill_mb = 0;
    FILE *fc = fopen("/mnt/fill.cfg", "r");
    if (fc) {
        if (fscanf(fc, "%d", &fill_mb) != 1)
            fill_mb = 0;
        fclose(fc);
    }
    struct statfs s0;
    statfs("/mnt", &s0);
    uint64_t bs = (uint64_t)s0.f_bsize, size = s0.f_blocks;
    printf("resizefstest: %llu blocks of %llu bytes\n", (unsigned long long)size, (unsigned long long)bs);
    int dn;
    CHECK(write_file("/mnt/pre", 1, 2, &dn) == 0, "the file before");
    /* what is refused */
    CHECK(resize("/mnt", size - 1) == -EINVAL, "shrinking: %ld", resize("/mnt", size - 1));
    CHECK(resize("/mnt", size) == 0, "the same size: %ld", resize("/mnt", size));
    CHECK(resize("/", size + 100) == -ENOTTY, "on the root (ramfs): %ld", resize("/", size + 100));
    pid_t pid = fork();
    if (pid == 0) {
        setresgid(1000, 1000, 1000);
        setresuid(1000, 1000, 1000);
        _exit(resize("/mnt", size + 100) == -EPERM ? 0 : 1);
    }
    int st;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "a user without CAP_SYS_RESOURCE");
    unsigned long long want;
    int experr, step = 0, files = 0;
    while (fscanf(cfg, "%llu %d", &want, &experr) == 2) {
        step++;
        long r = resize("/mnt", want);
        struct statfs s;
        statfs("/mnt", &s);
        if (experr) {
            CHECK(r == -experr, "step %d: %llu blocks: %ld, want -%d", step, want, r, experr);
            CHECK((uint64_t)s.f_blocks == size, "step %d: refused, yet %llu blocks", step, (unsigned long long)s.f_blocks);
            printf("resizefstest: step %d: %llu refused (%ld)\n", step, want, r);
            continue;
        }
        CHECK(r == 0, "step %d: %llu blocks: %ld", step, want, r);
        CHECK((uint64_t)s.f_blocks <= want && (uint64_t)s.f_blocks > size && want - (uint64_t)s.f_blocks < 32768,
              "step %d: %llu blocks asked, statfs says %llu (was %llu)", step, want, (unsigned long long)s.f_blocks,
              (unsigned long long)size);
        CHECK((uint64_t)s.f_bfree > (uint64_t)s0.f_bfree || step > 1, "step %d: no more free blocks", step);
        printf("resizefstest: step %d: %llu -> %llu blocks, %llu free\n", step, (unsigned long long)size,
               (unsigned long long)s.f_blocks, (unsigned long long)s.f_bfree);
        size = s.f_blocks;
        CHECK(read_file("/mnt/pre", 1, 2), "step %d: the file before reads back wrong", step);
        /* the new room: written (until full, or fill_mb), read back */
        int written = 0, full = 0;
        for (;;) {
            if (fill_mb && written >= fill_mb)
                break;
            char p[64];
            snprintf(p, sizeof p, "/mnt/f%d", files);
            int e = write_file(p, (unsigned)(100 + files), 16, &dn);
            written += dn;
            files++;
            if (e == ENOSPC) {
                full = 1;
                break;
            }
            CHECK(e == 0, "step %d: writing %s: %s", step, p, strerror(e));
            if (e)
                break;
        }
        int bad = 0;
        for (int i = 0; i < files; i++) {
            char p[64];
            struct stat sb;
            snprintf(p, sizeof p, "/mnt/f%d", i);
            if (stat(p, &sb) == 0 && !read_file(p, (unsigned)(100 + i), (int)(sb.st_size >> 20)))
                bad++;
        }
        CHECK(!bad, "step %d: %d files read back wrong", step, bad);
        statfs("/mnt", &s);
        printf("resizefstest: step %d: %d MiB written%s, %llu blocks free after\n", step, written,
               full ? " (full)" : "", (unsigned long long)s.f_bfree);
        if (full)   /* room for the next step's files: the last ones go */
            for (int i = files - 1; i >= 0 && i >= files - 4; i--) {
                char p[64];
                snprintf(p, sizeof p, "/mnt/f%d", i);
                unlink(p);
            }
    }
    fclose(cfg);
    sync();
    CHECK(umount("/mnt") == 0, "umount: %s", strerror(errno));
    printf("resizefstest: final %llu blocks\n", (unsigned long long)size);
    if (!fails)
        printf("resizefstest: ok (%d steps)\n", step);
    return fails != 0;
}

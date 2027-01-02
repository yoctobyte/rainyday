/* A power cut on ext4, driven by tools/powercuttest.sh (the host cuts the
   power: QEMU quits while this writes). /dev/vda holds the filesystem;
   PHASE says what to do:
     write    files kept/f.K, each written, fsync'd with its directory, then
              said ("powercut: synced K SIZE"), with unsynced churn between
              (files made, grown, renamed, deleted in churn/); never ends
              (the host cuts). K goes on from the highest kept file there.
     clean    mounted, one file written and fsync'd, unmounted cleanly (the
              host then sees a disk that was not clean stay "not clean")
     remount  a clean disk mounted read-only: writes EROFS; remount,rw: they
              work; remount,ro with a file open for writing: EBUSY; closed:
              read-only again, writes EROFS (the host then sees it clean)
     journal  a disk whose journal needs replaying (needs_recovery): mounted,
              but read-only (writes EROFS), and remount,rw EROFS: nothing
              written next to the journal (the host compares the image)
   The host checks the state, runs e2fsck and reads every synced file back. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("powercuttest: FAIL " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static unsigned char buf[1 << 20];

static void pattern(unsigned char *b, size_t n, unsigned k, size_t at)
{
    for (size_t i = 0; i < n; i++) {
        size_t p = at + i;
        b[i] = (unsigned char)(k * 131 + p * 7 + (p >> 12) * 29);
    }
}

static size_t size_of(unsigned k)
{
    return 4096 * (1 + (k * 37) % 200) + (k % 3) * 777;
}

static int write_all(int fd, unsigned k, size_t size)
{
    for (size_t at = 0; at < size;) {
        size_t n = size - at < sizeof buf ? size - at : sizeof buf;
        pattern(buf, n, k, at);
        if (write(fd, buf, n) != (ssize_t)n)
            return -1;
        at += n;
    }
    return 0;
}

static int fsync_dir(const char *d)
{
    int fd = open(d, O_RDONLY | O_DIRECTORY);
    if (fd < 0)
        return -1;
    int r = fsync(fd);
    close(fd);
    return r;
}

static void churn(unsigned k)
{
    char a[64], b[64];
    snprintf(a, sizeof a, "/mnt/churn/c.%u", k % 50);
    int fd = open(a, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        memset(buf, (int)k, sizeof buf);
        for (unsigned i = 0; i < 1 + k % 3; i++)
            if (write(fd, buf, sizeof buf) < 0)
                break;
        close(fd);
    }
    snprintf(a, sizeof a, "/mnt/churn/c.%u", (k + 25) % 50);
    unlink(a);
    snprintf(a, sizeof a, "/mnt/churn/c.%u", (k + 10) % 50);
    snprintf(b, sizeof b, "/mnt/churn/r.%u", k % 7);
    rename(a, b);
    snprintf(b, sizeof b, "/mnt/churn/r.%u", (k + 3) % 7);
    truncate(b, (off_t)(k % 5) * 100000);
}

static unsigned next_k(void)
{
    unsigned hi = 0;
    DIR *d = opendir("/mnt/kept");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        unsigned k;
        if (sscanf(e->d_name, "f.%u", &k) == 1 && k >= hi)
            hi = k + 1;
    }
    if (d)
        closedir(d);
    return hi;
}

static int mounted_ro(void)
{
    FILE *f = fopen("/proc/mounts", "r");
    char line[512];
    int ro = -1;
    while (f && fgets(line, sizeof line, f)) {
        char dev[128], dir[128], type[32], opts[256];
        if (sscanf(line, "%127s %127s %31s %255s", dev, dir, type, opts) == 4 && !strcmp(dir, "/mnt"))
            ro = !strncmp(opts, "ro", 2) && (opts[2] == ',' || !opts[2]);
    }
    if (f)
        fclose(f);
    return ro;
}

static int try_create(const char *p)
{
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return errno;
    close(fd);
    return 0;
}

int main(void)
{
    const char *phase = getenv("PHASE");
    if (!phase)
        phase = "write";
    mkdir("/mnt", 0755);
    if (!strcmp(phase, "write")) {
        CHECK(mount("/dev/vda", "/mnt", "ext4", 0, 0) == 0, "mount: %s", strerror(errno));
        mkdir("/mnt/kept", 0755);
        mkdir("/mnt/churn", 0755);
        fsync_dir("/mnt");
        unsigned k = next_k();
        printf("powercuttest: writing from %u\n", k);
        fflush(stdout);
        for (unsigned n = 0; n < 100000 && !fails; n++, k++) {
            char p[64];
            snprintf(p, sizeof p, "/mnt/kept/f.%u", k);
            int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            CHECK(fd >= 0, "create %s: %s", p, strerror(errno));
            if (fd < 0)
                break;
            size_t size = size_of(k);
            CHECK(write_all(fd, k, size) == 0, "write %s: %s", p, strerror(errno));
            churn(k);
            CHECK(fsync(fd) == 0, "fsync %s: %s", p, strerror(errno));
            close(fd);
            CHECK(fsync_dir("/mnt/kept") == 0, "fsync kept/: %s", strerror(errno));
            printf("powercut: synced %u %zu\n", k, size);
            fflush(stdout);
            churn(k + 1);
        }
        printf("powercuttest: FAIL the writer ended (no cut came)\n");
        return 1;
    }
    if (!strcmp(phase, "clean")) {
        CHECK(mount("/dev/vda", "/mnt", "ext4", 0, 0) == 0, "mount: %s", strerror(errno));
        int fd = open("/mnt/clean-round", O_WRONLY | O_CREAT | O_APPEND, 0644);
        CHECK(fd >= 0 && write(fd, "x", 1) == 1 && fsync(fd) == 0, "clean-round: %s", strerror(errno));
        if (fd >= 0)
            close(fd);
        CHECK(umount("/mnt") == 0, "umount: %s", strerror(errno));
    } else if (!strcmp(phase, "remount")) {
        CHECK(mount("/dev/vda", "/mnt", "ext4", MS_RDONLY, 0) == 0, "mount ro: %s", strerror(errno));
        CHECK(mounted_ro() == 1, "not ro in /proc/mounts");
        int e = try_create("/mnt/a");
        CHECK(e == EROFS, "create on ro: %s, not EROFS", strerror(e));
        CHECK(mount(0, "/mnt", 0, MS_REMOUNT, 0) == 0, "remount,rw: %s", strerror(errno));
        CHECK(mounted_ro() == 0, "not rw in /proc/mounts after remount,rw");
        e = try_create("/mnt/a");
        CHECK(e == 0, "create after remount,rw: %s", strerror(e));
        int fd = open("/mnt/a", O_WRONLY);
        CHECK(fd >= 0 && write(fd, "hello\n", 6) == 6, "write a: %s", strerror(errno));
        CHECK(mount(0, "/mnt", 0, MS_REMOUNT | MS_RDONLY, 0) < 0 && errno == EBUSY,
              "remount,ro with a file open for writing: not EBUSY");
        close(fd);
        CHECK(mount(0, "/mnt", 0, MS_REMOUNT | MS_RDONLY, 0) == 0, "remount,ro: %s", strerror(errno));
        e = try_create("/mnt/b");
        CHECK(e == EROFS, "create after remount,ro: %s, not EROFS", strerror(e));
        /* (left mounted read-only: the power off finds it clean) */
    } else if (!strcmp(phase, "journal")) {
        int r = mount("/dev/vda", "/mnt", "ext4", 0, 0);
        CHECK(r == 0, "mount: %s", strerror(errno));
        if (r == 0) {
            CHECK(mounted_ro() == 1, "a journal to replay, yet not ro in /proc/mounts");
            int e = try_create("/mnt/a");
            CHECK(e == EROFS, "create with a journal to replay: %s, not EROFS", strerror(e));
            CHECK(mount(0, "/mnt", 0, MS_REMOUNT, 0) < 0 && errno == EROFS, "remount,rw: not EROFS");
            e = try_create("/mnt/a");
            CHECK(e == EROFS, "create after the refused remount: %s, not EROFS", strerror(e));
            CHECK(umount("/mnt") == 0, "umount: %s", strerror(errno));
        }
    } else {
        printf("powercuttest: FAIL no phase %s\n", phase);
        return 1;
    }
    if (!fails)
        printf("powercuttest: ok\n");
    return fails != 0;
}

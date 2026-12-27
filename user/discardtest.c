/* discardtest: discard (0222). BLKDISCARD on each kind of disk QEMU gives
   with discard=unmap (units.sh: virtio-blk 24 MiB, NVMe 20 MiB, AHCI
   28 MiB, found by their sizes): a pattern written, discarded, read back
   as zeros (the image's hole), the sysfs limits said; the refusals (a
   descriptor open for reading, ranges not in whole blocks or past the
   end, BLKSECDISCARD, a device swapped on); a loop device over a tmpfs
   file: the file's blocks freed. Swap with SWAP_FLAG_DISCARD on the
   virtio disk: the area discarded at swapon, and a process's pages,
   written there, discarded by kswapd0 once it is gone. */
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
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/swap.h>
#include <linux/fs.h>
#include <linux/loop.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#define MB (1UL << 20)

static int fails;

static void check(const char *what, int ok)
{
    printf("discardtest: %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        fails++;
}

static uint64_t dev_size(const char *dev)
{
    int fd = open(dev, O_RDONLY);
    uint64_t n = 0;
    if (fd >= 0) {
        if (ioctl(fd, BLKGETSIZE64, &n) < 0)
            n = 0;
        close(fd);
    }
    return n;
}

static long sys_num(const char *dev, const char *file)
{
    char p[96], b[32];
    snprintf(p, sizeof p, "/sys/block/%s/queue/%s", strrchr(dev, '/') + 1, file);
    int fd = open(p, O_RDONLY);
    if (fd < 0)
        return -1;
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0)
        return -1;
    b[n] = 0;
    return atol(b);
}

static int all(const uint8_t *p, size_t n, uint8_t v)
{
    for (size_t i = 0; i < n; i++)
        if (p[i] != v)
            return 0;
    return 1;
}

static uint8_t buf[2 * MB];

/* 2 MiB of 0xA5 at 1 MiB; the second MiB of it discarded: zeros there,
   the first still as written */
static void disk(const char *kind, const char *dev)
{
    char w[128];
    long max = sys_num(dev, "discard_max_bytes"), gran = sys_num(dev, "discard_granularity");
    snprintf(w, sizeof w, "%s %s: discard_max_bytes %ld, granularity %ld", kind, dev, max, gran);
    check(w, max > 0 && gran > 0);
    int fd = open(dev, O_RDWR);
    memset(buf, 0xA5, sizeof buf);
    snprintf(w, sizeof w, "%s: the pattern written", kind);
    check(w, fd >= 0 && pwrite(fd, buf, sizeof buf, MB) == (ssize_t)sizeof buf && fsync(fd) == 0);
    uint64_t r[2] = { 2 * MB, MB };
    snprintf(w, sizeof w, "%s: BLKDISCARD", kind);
    int d = ioctl(fd, BLKDISCARD, r);
    check(w, d == 0);
    if (d < 0)
        printf("discardtest: (errno %d)\n", errno);
    memset(buf, 0x11, sizeof buf);
    snprintf(w, sizeof w, "%s: read back: the first MiB as written, the discarded one zeros", kind);
    check(w, pread(fd, buf, sizeof buf, MB) == (ssize_t)sizeof buf && all(buf, MB, 0xA5) && all(buf + MB, MB, 0));
    close(fd);
}

static const char *find(uint64_t size, const char *const *names)
{
    for (int i = 0; names[i]; i++)
        if (dev_size(names[i]) == size)
            return names[i];
    return 0;
}

static int loop_attach(const char *file, char *dev, size_t n)
{
    int ctl = open("/dev/loop-control", O_RDWR);
    int k = ctl >= 0 ? ioctl(ctl, LOOP_CTL_GET_FREE) : -1;
    if (ctl >= 0)
        close(ctl);
    if (k < 0)
        return -1;
    snprintf(dev, n, "/dev/loop%d", k);
    int fd = open(dev, O_RDWR), b = open(file, O_RDWR);
    int r = fd >= 0 && b >= 0 ? ioctl(fd, LOOP_SET_FD, b) : -1;
    if (b >= 0)
        close(b);
    return r < 0 ? -1 : fd;
}

static int put(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, text, strlen(text)) == (ssize_t)strlen(text) ? 0 : -1;
    close(fd);
    return r;
}

static long vmstat(const char *name)
{
    static char b[4096];
    int fd = open("/proc/vmstat", O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, b, sizeof b - 1) : -1;
    if (fd >= 0)
        close(fd);
    if (n <= 0)
        return -1;
    b[n] = 0;
    char *p = strstr(b, name);
    return p ? atol(p + strlen(name) + 1) : -1;
}

/* the disk's pages after the header that hold anything (read around the
   cache: O_DIRECT) */
static long busy_pages(const char *dev, uint64_t size)
{
    int fd = open(dev, O_RDONLY | O_DIRECT);
    uint8_t *p = mmap(0, MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    long busy = 0;
    for (uint64_t off = 0; fd >= 0 && off < size; off += MB) {
        if (pread(fd, p, MB, (off_t)off) != (ssize_t)MB)
            return -1;
        for (uint64_t k = off ? 0 : 4096; k < MB; k += 4096)
            busy += !all(p + k, 4096, 0);
    }
    if (fd >= 0)
        close(fd);
    munmap(p, MB);
    return fd >= 0 ? busy : -1;
}

static void swap_tests(const char *dev)
{
    uint64_t size = dev_size(dev);
    int fd = open(dev, O_RDWR);
    memset(buf, 0xA5, sizeof buf);
    int ok = fd >= 0;
    for (uint64_t off = 0; ok && off < size; off += sizeof buf)
        ok = pwrite(fd, buf, sizeof buf, (off_t)off) == (ssize_t)sizeof buf;
    static uint8_t h[4096];
    uint32_t version = 1, last = (uint32_t)(size / 4096 - 1);
    memcpy(h + 1024, &version, 4);
    memcpy(h + 1028, &last, 4);
    memcpy(h + 4096 - 10, "SWAPSPACE2", 10);
    check("swap: the disk filled, a swap header", ok && pwrite(fd, h, sizeof h, 0) == (ssize_t)sizeof h && fsync(fd) == 0);
    close(fd);
    put("/sys/module/zswap/parameters/enabled", "N");  /* (pages straight to the disk) */
    check("swap: swapon with SWAP_FLAG_DISCARD", swapon(dev, SWAP_FLAG_DISCARD) == 0);
    long b0 = busy_pages(dev, size);
    printf("discardtest: (pages holding anything after swapon: %ld)\n", b0);
    check("swap: the area discarded at swapon", b0 == 0);
    mkdir("/tmp/dcg", 0755);
    mount("cgroup2", "/tmp/dcg", "cgroup2", 0, 0);
    put("/tmp/dcg/cgroup.subtree_control", "+memory");
    mkdir("/tmp/dcg/f", 0755);
    check("swap: a cgroup of 8 MiB", put("/tmp/dcg/f/memory.max", "8M") == 0);
    long wb0 = vmstat("zswpwb");
    int q[2], q2[2];
    pipe(q);
    pipe(q2);
    pid_t c = fork();
    if (c == 0) {
        char me[16], x = 0;
        snprintf(me, sizeof me, "%d", getpid());
        put("/tmp/dcg/f/cgroup.procs", me);
        unsigned long n = 16 * MB / 4096;
        uint64_t *m = mmap(0, n * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (unsigned long i = 0; i < n * 512; i++)
            m[i] = i * 0x9E3779B97F4A7C15ull;
        write(q[1], &x, 1);
        read(q2[0], &x, 1);
        _exit(0);
    }
    char x;
    read(q[0], &x, 1);
    long wb = vmstat("zswpwb") - wb0, b1 = busy_pages(dev, size);
    printf("discardtest: (pages written to the disk: %ld; holding anything: %ld)\n", wb, b1);
    check("swap: a process's pages on the disk", wb > 1024 && b1 > 1024);
    write(q2[1], &x, 1);
    int st;
    waitpid(c, &st, 0);
    sleep(2);                           /* (kswapd0's discard: 256 slots freed wake it) */
    long b2 = busy_pages(dev, size);
    printf("discardtest: (holding anything once it is gone: %ld)\n", b2);
    check("swap: its freed slots discarded", b2 >= 0 && b2 < 256);
    check("swap: swapoff", swapoff(dev) == 0);
    put("/sys/module/zswap/parameters/enabled", "Y");
    rmdir("/tmp/dcg/f");
    put("/tmp/dcg/cgroup.subtree_control", "-memory");
    umount("/tmp/dcg");
}

static int put_file(const char *path, uint8_t v, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    memset(buf, v, sizeof buf);
    int ok = fd >= 0;
    for (size_t at = 0; ok && at < n; at += sizeof buf)
        ok = write(fd, buf, n - at < sizeof buf ? n - at : sizeof buf) > 0;
    ok = ok && fsync(fd) == 0;
    if (fd >= 0)
        close(fd);
    return ok;
}

static int file_is(const char *path, uint8_t v, size_t n)
{
    int fd = open(path, O_RDONLY);
    int ok = fd >= 0;
    for (size_t at = 0; ok && at < n; at += sizeof buf) {
        size_t k = n - at < sizeof buf ? n - at : sizeof buf;
        ok = read(fd, buf, k) == (ssize_t)k && all(buf, k, v);
    }
    if (fd >= 0)
        close(fd);
    return ok;
}

static int mounts_say(const char *what)
{
    static char b[8192];
    int fd = open("/proc/mounts", O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, b, sizeof b - 1) : -1;
    if (fd >= 0)
        close(fd);
    if (n <= 0)
        return 0;
    b[n] = 0;
    char *l = strstr(b, " /tmp/dtm ");
    char *e = l ? strchr(l, '\n') : 0;
    if (!l || !e)
        return 0;
    *e = 0;
    return strstr(l, what) != 0;
}

static uint8_t tbyte(int n, size_t i)
{
    return (uint8_t)(n * 7 + i + (i >> 12) * 29);
}

/* files written and synced, cut short at random (no sync), the disk
   unmounted and mounted again: every byte left as written (with
   discard and without: a truncate must never touch what it keeps) */
static int trunc_tests(const char *dev, const char *opts)
{
    int bad = 0;
    char p[64];
    size_t len[24];
    if (mount(dev, "/tmp/dtm", "ext4", 0, opts) < 0)
        return -1;
    for (int n = 0; n < 24; n++) {
        size_t sz = 4096 * (size_t)(1 + (n * 7) % 37) + (size_t)((n * 13) % 123);
        snprintf(p, sizeof p, "/tmp/dtm/tr%d", n);
        int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        for (size_t i = 0; i < sz; i++)
            buf[i] = tbyte(n, i);
        if (fd < 0 || write(fd, buf, sz) != (ssize_t)sz || fsync(fd) < 0)
            bad++;
        if (fd >= 0)
            close(fd);
        len[n] = n % 3 == 0 ? sz : (size_t)((n * 2654435761u) % sz);
    }
    for (int n = 0; n < 24; n++) {
        snprintf(p, sizeof p, "/tmp/dtm/tr%d", n);
        if (len[n] != 4096 * (size_t)(1 + (n * 7) % 37) + (size_t)((n * 13) % 123) && truncate(p, (off_t)len[n]) < 0)
            bad++;
    }
    umount("/tmp/dtm");
    if (mount(dev, "/tmp/dtm", "ext4", 0, opts) < 0)
        return -1;
    for (int n = 0; n < 24; n++) {
        snprintf(p, sizeof p, "/tmp/dtm/tr%d", n);
        int fd = open(p, O_RDONLY);
        ssize_t k = fd >= 0 ? read(fd, buf, sizeof buf) : -1;
        int wrong = k != (ssize_t)len[n];
        for (ssize_t i = 0; !wrong && i < k; i++)
            wrong = buf[i] != tbyte(n, (size_t)i);
        if (wrong) {
            int z = 0;
            for (ssize_t i = 0; i < k; i++)
                z += buf[i] != tbyte(n, (size_t)i);
            printf("discardtest: (tr%d: %zd bytes, %zu wanted, %d wrong)\n", n, k, len[n], z);
            bad++;
        }
        if (fd >= 0)
            close(fd);
        unlink(p);
    }
    umount("/tmp/dtm");
    return bad;
}

/* -o discard: a deleted file's blocks told at once (no FITRIM); blocks
   freed and taken again at once never lose the new data (a run told after
   its block was reused would); nodiscard: not told */
/* the disk filled, the file deleted and the disk filled again at once,
   with no sync between: freed blocks are held back till what let them go
   is written, but never so that a write says ENOSPC with room there */
static int refill_test(const char *dev, const char *opts)
{
    if (mount(dev, "/tmp/dtm", "ext4", 0, opts) < 0)
        return 0;
    struct statvfs v;
    int ok = statvfs("/tmp/dtm", &v) == 0;
    size_t room = ok ? (size_t)v.f_bavail * v.f_frsize : 0;
    size_t n = room > 2 * MB ? room - 2 * MB : 0;
    ok = ok && n > 4 * MB && put_file("/tmp/dtm/fill1", 'F', n) && unlink("/tmp/dtm/fill1") == 0 &&
         put_file("/tmp/dtm/fill2", 'G', n) && file_is("/tmp/dtm/fill2", 'G', n) && unlink("/tmp/dtm/fill2") == 0;
    printf("discardtest: (refilled %zu bytes of %zu free, -o %s)\n", n, room, opts);
    umount("/tmp/dtm");
    return ok;
}

static void online_tests(const char *dev)
{
    check("filled, emptied, filled again at once (nodiscard)", refill_test(dev, "nodiscard"));
    check("filled, emptied, filled again at once (discard)", refill_test(dev, "discard"));
    check("sync() whatever its first register holds (it once took it for syncfs's fd)", syscall(SYS_sync, -1L) == 0);
    check("truncated after their fsync, remounted: what is left as written (nodiscard)", trunc_tests(dev, "nodiscard") == 0);
    check("truncated after their fsync, remounted: what is left as written (discard)", trunc_tests(dev, "discard") == 0);
    check("online: mounted -o discard", mount(dev, "/tmp/dtm", "ext4", 0, "discard") == 0);
    check("online: /proc/mounts says discard", mounts_say(",discard"));
    check("online: a 4 MiB file", put_file("/tmp/dtm/a", 'A', 4 * MB));
    long b0 = busy_pages(dev, 16 * MB);
    check("online: deleted", unlink("/tmp/dtm/a") == 0);
    long bq = busy_pages(dev, 16 * MB);
    sync();                             /* (told once what let them go is written: at a sync) */
    long b1 = busy_pages(dev, 16 * MB);
    printf("discardtest: (before the sync: %ld pages holding anything)\n", bq);
    printf("discardtest: (pages holding anything: %ld with the file, %ld once deleted)\n", b0, b1);
    check("online: its blocks told after the sync, no FITRIM", b1 >= 0 && b1 < b0 - 900);
    /* freed and taken again straight away, many times */
    int ok = 1;
    char p[64];
    for (int i = 0; i < 200 && ok; i++) {
        snprintf(p, sizeof p, "/tmp/dtm/t%d", i);
        ok = put_file(p, (uint8_t)('a' + i % 26), 64 * 1024 + (size_t)(i % 7) * 4096);
        if (ok && i % 10 != 9)
            ok = unlink(p) == 0;
    }
    check("online: 200 files made, 180 deleted at once", ok);
    check("online: a file over freed blocks", put_file("/tmp/dtm/b", 'B', 4 * MB) && unlink("/tmp/dtm/b") == 0 &&
                                              put_file("/tmp/dtm/c", 'C', 4 * MB));
    check("online: umount", umount("/tmp/dtm") == 0);
    check("online: mounted again", mount(dev, "/tmp/dtm", "ext4", 0, 0) == 0);
    ok = file_is("/tmp/dtm/c", 'C', 4 * MB) && file_is("/tmp/dtm/keep", 'K', 65536);
    for (int i = 9; i < 200 && ok; i += 10) {
        snprintf(p, sizeof p, "/tmp/dtm/t%d", i);
        ok = file_is(p, (uint8_t)('a' + i % 26), 64 * 1024 + (size_t)(i % 7) * 4096);
    }
    check("online: every file kept as written (nothing told once reused)", ok);
    check("online: without discard, /proc/mounts says nothing of it", !mounts_say("discard"));
    umount("/tmp/dtm");
    check("online: nodiscard", mount(dev, "/tmp/dtm", "ext4", 0, "nodiscard") == 0 && !mounts_say("discard"));
    umount("/tmp/dtm");
}

/* FITRIM: the ext4 image units.sh made, on the disk; its big file gone,
   the free blocks told; the other file as it was */
static void trim_tests(const char *dev)
{
    int img = open("/dtfs.img", O_RDONLY), fd = open(dev, O_WRONLY);
    int ok = img >= 0 && fd >= 0;
    ssize_t n;
    while (ok && (n = read(img, buf, sizeof buf)) > 0)
        ok = write(fd, buf, (size_t)n) == n;
    check("fitrim: the ext4 image on the disk", ok && fsync(fd) == 0);
    close(img);
    close(fd);
    mkdir("/tmp/dtm", 0755);
    check("fitrim: mounted", mount(dev, "/tmp/dtm", "ext4", 0, 0) == 0);
    check("fitrim: its big file deleted", unlink("/tmp/dtm/big") == 0);
    sync();
    long b0 = busy_pages(dev, 16 * MB);
    int d = open("/tmp/dtm", O_RDONLY | O_DIRECTORY);
    struct fstrim_range r = { 0, ~0ull, 0 };
    int t = ioctl(d, FITRIM, &r);
    if (t < 0)
        printf("discardtest: (FITRIM: errno %d)\n", errno);
    printf("discardtest: (FITRIM told %llu bytes)\n", (unsigned long long)r.len);
    check("fitrim: FITRIM, the freed 8 MiB at least", t == 0 && r.len >= 8 * MB);
    close(d);
    check("fitrim: umount", umount("/tmp/dtm") == 0);
    long b1 = busy_pages(dev, 16 * MB);
    printf("discardtest: (pages holding anything: %ld with the file deleted, %ld after FITRIM)\n", b0, b1);
    check("fitrim: the freed blocks hold nothing now", b0 > 2048 && b1 < b0 - 2000);
    check("fitrim: mounted again", mount(dev, "/tmp/dtm", "ext4", 0, 0) == 0);
    int k = open("/tmp/dtm/keep", O_RDONLY);
    check("fitrim: the other file as written", k >= 0 && read(k, buf, 65536) == 65536 && all(buf, 65536, 'K'));
    close(k);
    umount("/tmp/dtm");
    online_tests(dev);
}

static void loop_tests(void)
{
    mkdir("/tmp/dt", 0755);
    check("a tmpfs", mount("tmpfs", "/tmp/dt", "tmpfs", 0, "size=64m") == 0);
    int f = open("/tmp/dt/img", O_RDWR | O_CREAT | O_TRUNC, 0600);
    memset(buf, 0x5A, sizeof buf);
    int ok = f >= 0;
    for (int i = 0; i < 4 && ok; i++)
        ok = write(f, buf, sizeof buf) == (ssize_t)sizeof buf;
    close(f);
    struct stat st0, st1;
    check("an 8 MiB file, written", ok && stat("/tmp/dt/img", &st0) == 0 && st0.st_blocks >= 16384);
    char dev[32];
    int fd = loop_attach("/tmp/dt/img", dev, sizeof dev);
    check("a loop device on it", fd >= 0);
    if (fd < 0)
        return;
    uint64_t r[2] = { 2 * MB, 4 * MB };
    check("loop: BLKDISCARD", ioctl(fd, BLKDISCARD, r) == 0);
    check("loop: the file's blocks freed (4 MiB)",
          stat("/tmp/dt/img", &st1) == 0 && st0.st_blocks - st1.st_blocks >= 8192);
    memset(buf, 0x11, sizeof buf);
    check("loop: zeros there", pread(fd, buf, sizeof buf, 2 * MB) == (ssize_t)sizeof buf && all(buf, sizeof buf, 0));
    check("loop: the rest as written", pread(fd, buf, MB, 6 * MB) == (ssize_t)MB && all(buf, MB, 0x5A));

    /* the refusals */
    int ro = open(dev, O_RDONLY);
    uint64_t one[2] = { 0, 4096 };
    check("open for reading: EBADF", ro >= 0 && ioctl(ro, BLKDISCARD, one) < 0 && errno == EBADF);
    close(ro);
    uint64_t odd[2] = { 100, 4096 }, past[2] = { 4 * MB, 8 * MB };
    check("not whole blocks: EINVAL", ioctl(fd, BLKDISCARD, odd) < 0 && errno == EINVAL);
    check("past the end: EINVAL", ioctl(fd, BLKDISCARD, past) < 0 && errno == EINVAL);
    check("BLKSECDISCARD: EOPNOTSUPP", ioctl(fd, BLKSECDISCARD, one) < 0 && errno == EOPNOTSUPP);
    static uint8_t h[4096];
    uint32_t version = 1, last = 2047;
    memcpy(h + 1024, &version, 4);
    memcpy(h + 1028, &last, 4);
    memcpy(h + 4096 - 10, "SWAPSPACE2", 10);
    check("a swap header", pwrite(fd, h, sizeof h, 0) == (ssize_t)sizeof h && fsync(fd) == 0);
    if (swapon(dev, 0) == 0) {
        check("swapped on: EBUSY", ioctl(fd, BLKDISCARD, one) < 0 && errno == EBUSY);
        check("swapoff", swapoff(dev) == 0);
    } else
        check("swapon the loop device", 0);
    ioctl(fd, LOOP_CLR_FD, 0);
    close(fd);
    umount("/tmp/dt");
}

int main(void)
{
    mkdir("/sys", 0755);
    mount("sysfs", "/sys", "sysfs", 0, 0);      /* (the units VM has none) */
    static const char *const vd[] = { "/dev/vda", "/dev/vdb", "/dev/vdc", "/dev/vdd", 0 };
    static const char *const nv[] = { "/dev/nvme0n1", "/dev/nvme1n1", 0 };
    static const char *const sd[] = { "/dev/sda", "/dev/sdb", "/dev/sdc", 0 };
    const char *v = find(24 * MB, vd), *n = find(20 * MB, nv), *s = find(28 * MB, sd);
    if (v)
        disk("virtio-blk", v);
    if (n)
        disk("nvme", n);
    if (s)
        disk("ahci", s);
    check("the three disks there (units.sh gives them on x86-64)", v && n && s);
    if (v)
        swap_tests(v);
    if (v && access("/dtfs.img", R_OK) == 0)
        trim_tests(v);
    else
        check("fitrim: the image there (units.sh needs the host's mke2fs)", 0);
    loop_tests();
    printf("discardtest: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}

/* cutchurntest: the guest half of tools/cuttest.sh (a power cut in the
   middle of discard and swap-file writes). /dev/vda is an ext4 image with
   no journal; mounted -o discard, it is churned until QEMU is killed:
   files made, written, truncated, punched and deleted, FITRIM now and
   then, a swap file on the same filesystem (SWAP_FLAG_DISCARD) kept busy
   by a child in a small cgroup. Every so often a keep file, keep-R-N:
   written, fsynced with its directory, then "cutchurntest: kept R N" on
   the console; the host checks every one of those after the cut (e2fsck,
   debugfs). shr-R-N the same ("shrinkable R N"), then cut short at random
   and not synced: after the cut any length up to its own, but every byte
   left as written (a block told to the disk before the inode that let it
   go was written would read back as zeros). Each boot first reads back every keep file it finds (earlier
   rounds'): a wrong byte is a FAIL here too. Never ends by itself. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/falloc.h>
#include <linux/fs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/swap.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PG 4096UL
#define MB (1UL << 20)
#define M "/tmp/cut"

static uint8_t buf[256 * 1024];
static uint64_t rs;

static uint64_t rnd(void)
{
    rs ^= rs << 13;
    rs ^= rs >> 7;
    rs ^= rs << 17;
    return rs;
}

/* keep-R-N: its size and bytes (tools/cuttest.sh makes the same) */
static size_t keep_size(int r, int n)
{
    return 4096 * (size_t)(1 + (n * 7 + r) % 37) + (size_t)((n * 13 + r) % 123);
}

static uint8_t keep_byte(int r, int n, size_t i)
{
    return (uint8_t)(r * 131 + n * 7 + i + (i >> 12) * 29);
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

static int dir_sync(void)
{
    int d = open(M, O_RDONLY | O_DIRECTORY);
    int r = d >= 0 && fsync(d) == 0;
    if (d >= 0)
        close(d);
    return r;
}

static void write_keep(int r, int n, const char *kind)
{
    /* written under another name, fsynced, then renamed and the directory
       synced (as careful programs save): a cut before that leaves only the
       other name, which no check looks at (once the guest read back every
       keep-* there, those cut halfway too: not a lost write) */
    char p[64], q[64];
    snprintf(p, sizeof p, M "/w-%s-%d-%d", kind, r, n);
    snprintf(q, sizeof q, M "/%s-%d-%d", kind, r, n);
    size_t sz = keep_size(r, n);
    int fd = open(p, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;
    if (sz && rnd() % 2 == 0) {         /* (half of them through a shared mapping, msynced) */
        uint8_t *m = ftruncate(fd, (off_t)sz) == 0 ? mmap(0, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
        if (m == MAP_FAILED) {
            close(fd);
            return;
        }
        for (size_t i = 0; i < sz; i++)
            m[i] = keep_byte(r, n, i);
        int ok = msync(m, sz, MS_SYNC) == 0;
        munmap(m, sz);
        ok = ok && fsync(fd) == 0;
        close(fd);
        if (ok && rename(p, q) == 0 && dir_sync())
            printf("cutchurntest: %s %d %d\n", kind[0] == 'k' ? "kept" : "shrinkable", r, n);
        return;
    }
    for (size_t at = 0; at < sz;) {
        size_t k = sz - at < sizeof buf ? sz - at : sizeof buf;
        for (size_t i = 0; i < k; i++)
            buf[i] = keep_byte(r, n, at + i);
        if (write(fd, buf, k) != (ssize_t)k) {
            close(fd);
            return;
        }
        at += k;
    }
    int ok = fsync(fd) == 0;
    close(fd);
    if (ok && rename(p, q) == 0 && dir_sync())
        printf("cutchurntest: %s %d %d\n", kind[0] == 'k' ? "kept" : "shrinkable", r, n);
}

/* every keep file there: as written */
static int check_keeps(void)
{
    DIR *d = opendir(M);
    int seen = 0, bad = 0;
    struct dirent *e;
    while (d && (e = readdir(d))) {
        int r, n, shr = 0;
        if (sscanf(e->d_name, "keep-%d-%d", &r, &n) != 2 && !(shr = sscanf(e->d_name, "shr-%d-%d", &r, &n) == 2))
            continue;
        char p[300];
        snprintf(p, sizeof p, M "/%s", e->d_name);
        int fd = open(p, O_RDONLY);
        struct stat st;
        size_t sz = keep_size(r, n);
        int ok = fd >= 0 && fstat(fd, &st) == 0 && (shr ? (size_t)st.st_size <= sz : (size_t)st.st_size == sz);
        long cut_at = -1;               /* (the smallest cut told: zeros from it on are allowed) */
        if (shr) {
            char c[300];
            snprintf(c, sizeof c, M "/cut-%d-%d", r, n);
            FILE *cf = fopen(c, "r");
            if (cf) {
                if (fscanf(cf, "%ld", &cut_at) != 1)
                    cut_at = -1;
                fclose(cf);
            }
        }
        if (shr && ok)
            sz = (size_t)st.st_size;    /* (truncated or not: what is left as written) */
        char why[160] = "";
        if (!ok)
            snprintf(why, sizeof why, "(open/stat: size %lld, %zu meant)", fd >= 0 ? (long long)st.st_size : -1LL,
                     keep_size(r, n));
        int shorts = 0;
        for (size_t at = 0; ok && at < sz;) {
            size_t k = sz - at < sizeof buf ? sz - at : sizeof buf;
            ssize_t got = read(fd, buf, k);
            if (got <= 0) {
                snprintf(why, sizeof why, "(read at %zu of %zu: %zd, %s)", at, sz, got, got < 0 ? strerror(errno) : "early end");
                ok = 0;
                break;
            }
            shorts += got != (ssize_t)k;
            for (size_t i = 0; ok && i < (size_t)got; i++)
                if (buf[i] != keep_byte(r, n, at + i) && !(cut_at >= 0 && at + i >= (size_t)cut_at && buf[i] == 0)) {     /* (past the cut: as written, or zeros) */
                    size_t j = i;
                    while (j < (size_t)got && buf[j] != keep_byte(r, n, at + j))
                        j++;
                    snprintf(why, sizeof why, "(byte %zu of %zu: %#x, %#x meant; %zu wrong from there, %s)", at + i, sz,
                             buf[i], keep_byte(r, n, at + i), j - i, buf[i] == 0 ? "zeros?" : "other data");
                    ok = 0;
                }
            at += (size_t)got;
        }
        if (shorts)
            printf("cutchurntest: (%s: %d short reads, each went on)\n", e->d_name, shorts);
        if (fd >= 0)
            close(fd);
        if (!ok) {
            printf("cutchurntest: FAIL %s not as written %s\n", e->d_name, why);
            bad++;
        }
        seen++;
    }
    if (d)
        closedir(d);
    printf("cutchurntest: (%d keep files read back, %d wrong)\n", seen, bad);
    return bad;
}

static void swap_child(void)
{
    mkdir("/tmp/cutcg", 0755);
    mount("cgroup2", "/tmp/cutcg", "cgroup2", 0, 0);
    put("/tmp/cutcg/cgroup.subtree_control", "+memory");
    mkdir("/tmp/cutcg/s", 0755);
    put("/tmp/cutcg/s/memory.max", "8M");
    pid_t c = fork();
    if (c != 0)
        return;
    char me[16];
    snprintf(me, sizeof me, "%d", getpid());
    put("/tmp/cutcg/s/cgroup.procs", me);
    size_t n = 20 * MB;
    uint8_t *m = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    madvise(m, n, MADV_NOHUGEPAGE);
    for (uint64_t x = 1;; x++)
        for (size_t i = 0; i < n; i += PG)
            m[i + (x % 512) * 8] = (uint8_t)(x + i);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    mkdir("/sys", 0755);
    mount("sysfs", "/sys", "sysfs", 0, 0);
    mkdir(M, 0755);
    static char cmd[1024];
    int cf = open("/proc/cmdline", O_RDONLY);
    ssize_t cn = cf >= 0 ? read(cf, cmd, sizeof cmd - 1) : -1;
    if (cf >= 0)
        close(cf);
    cmd[cn > 0 ? cn : 0] = 0;
    const char *opts = strstr(cmd, "cut.nodiscard") ? "nodiscard" : "discard";
    printf("cutchurntest: (mounted -o %s)\n", opts);
    if (mount("/dev/vda", M, "ext4", 0, opts) < 0) {
        printf("cutchurntest: FAIL mount -o discard: %s\n", strerror(errno));
        return 1;
    }
    int round = 0;
    FILE *f = fopen(M "/round", "r");
    if (f) {
        if (fscanf(f, "%d", &round) != 1)
            round = 0;
        fclose(f);
    }
    round++;
    f = fopen(M "/round", "w");
    if (f) {
        fprintf(f, "%d\n", round);
        fflush(f);
        fsync(fileno(f));
        fclose(f);
    }
    dir_sync();
    printf("cutchurntest: (round %d)\n", round);
    int bad = check_keeps();
    printf("cutchurntest: round %d checked%s\n", round, bad ? " FAIL" : "");
    printf("cutchurntest: (checks of round %d done)\n", round);   /* (the same said twice: cuttest's
                                       stall test, should a kernel line break into one of them) */
    rs = 0x1234567u + (uint64_t)round * 0x9e3779b97f4a7c15ull;
    /* a swap file on it: made anew each boot (the last one's dropped) */
    unlink(M "/swapfile");
    int sf = open(M "/swapfile", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    memset(buf, 0, sizeof buf);
    int ok = sf >= 0;
    for (int i = 0; ok && i < 64; i++)
        ok = write(sf, buf, sizeof buf) == (ssize_t)sizeof buf;
    static uint8_t h[PG];
    uint32_t version = 1, last = 16 * MB / PG - 1;
    memcpy(h + 1024, &version, 4);
    memcpy(h + 1028, &last, 4);
    memcpy(h + PG - 10, "SWAPSPACE2", 10);
    ok = ok && pwrite(sf, h, PG, 0) == (ssize_t)PG && fsync(sf) == 0;
    if (sf >= 0)
        close(sf);
    if (ok && swapon(M "/swapfile", opts[0] == 'd' ? SWAP_FLAG_DISCARD : 0) == 0) {
        printf("cutchurntest: (a swap file on it, busy)\n");
        swap_child();
    } else
        printf("cutchurntest: (no swap file: %s)\n", strerror(errno));
    int keeps = 0, shrs = 0;
    for (long op = 0;; op++) {
        char p[64];
        int t = (int)(rnd() % 40);
        snprintf(p, sizeof p, M "/t%d", t);
        switch (rnd() % 10) {
        case 0: case 1: case 2: {       /* written, maybe synced */
            int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            size_t n = (size_t)(rnd() % (2 * MB));
            memset(buf, (int)(op & 0xff), sizeof buf);
            for (size_t at = 0; fd >= 0 && at < n; at += sizeof buf)
                if (write(fd, buf, n - at < sizeof buf ? n - at : sizeof buf) < 0)
                    break;
            if (fd >= 0) {
                if (rnd() & 1)
                    fsync(fd);
                close(fd);
            }
            break;
        }
        case 3: case 4:
            unlink(p);
            break;
        case 5:
            truncate(p, (off_t)(rnd() % MB));
            break;
        case 6: {
            int fd = open(p, O_WRONLY);
            if (fd >= 0) {
                fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)(rnd() % MB) & ~4095,
                          (off_t)(rnd() % (512 * 1024)));
                close(fd);
            }
            break;
        }
        case 7:
            if (rnd() % 2 == 0) {       /* a churn file written through a shared mapping, never
                                           synced: bdflush and munmap write it, racing the
                                           truncates and unlinks; never into another file's blocks */
                int fd = open(p, O_RDWR);
                struct stat st;
                if (fd >= 0 && fstat(fd, &st) == 0 && st.st_size >= 4096) {
                    size_t len = (size_t)st.st_size & ~(size_t)4095;
                    uint8_t *m = mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
                    if (m != MAP_FAILED) {
                        for (int k = 0; k < 16; k++)
                            m[(rnd() % (len / 4096)) * 4096 + rnd() % 4096] = (uint8_t)op;
                        if (rnd() % 4)          /* (mostly left mapped a while: unmapped at the next) */
                            munmap(m, len);
                    }
                }
                if (fd >= 0)
                    close(fd);
            } else if (rnd() % 8 == 0) {
                struct fstrim_range fr = { 0, ~0ULL, 0 };
                int d = open(M, O_RDONLY | O_DIRECTORY);
                if (d >= 0) {
                    ioctl(d, FITRIM, &fr);
                    close(d);
                }
            }
            break;
        case 8:                         /* a synced shrinkable file cut short, not synced */
            if (shrs && rnd() % 2 == 0) {
                char q[64];
                int k = (int)(rnd() % (uint64_t)shrs);
                snprintf(q, sizeof q, M "/shr-%d-%d", round, k);
                struct stat qs;         /* (only ever shorter: a longer length is a hole, zeros) */
                off_t to = (off_t)(rnd() % (keep_size(round, k) + 1));
                if (stat(q, &qs) == 0 && to < qs.st_size) {
                    /* the cut told first (and kept on the disk): a power cut in
                       the middle of it may leave the old size over the new
                       end's zeros (inode and extent leaf are separate blocks,
                       written in either order), bytes the program asked away */
                    char c[64], v[32];
                    snprintf(c, sizeof c, M "/cut-%d-%d", round, k);
                    long had = -1;
                    FILE *cf = fopen(c, "r");
                    if (cf) {
                        if (fscanf(cf, "%ld", &had) != 1)
                            had = -1;
                        fclose(cf);
                    }
                    if (had < 0 || to < had) {
                        int cfd = open(c, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                        snprintf(v, sizeof v, "%ld\n", (long)to);
                        int ok = cfd >= 0 && write(cfd, v, strlen(v)) == (ssize_t)strlen(v) && fsync(cfd) == 0;
                        if (cfd >= 0)
                            close(cfd);
                        if (!ok || !dir_sync())
                            break;
                        printf("cutchurntest: cutting %d %d %ld\n", round, k, (long)to);
                    }
                    if (truncate(q, to) < 0)
                        break;
                }
            }
            break;
        default:
            if (rnd() % 3 == 0)
                write_keep(round, keeps++, "keep");
            else if (rnd() % 2 == 0)
                write_keep(round, shrs++, "shr");
        }
    }
}

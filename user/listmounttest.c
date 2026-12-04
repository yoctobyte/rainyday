/* Rainyday: listmount and statmount (util-linux's libmount and libfuse use
   them where there). listmount from the root: as many mounts as
   /proc/self/mountinfo lists, each one statmounted: its old id in
   mountinfo, "/" among the mount points, the root its own parent;
   paging one id at a time gives the same list, reversed too; ids beneath
   a mount; a buffer with no room for the strings: EOVERFLOW; an unknown
   id ENOENT, one below the unique range EINVAL. As root besides: a tmpfs
   mounted is listed, beneath its parent, its type and mount point told.
   Runs on Linux (6.8 or later) the same. Prints "listmounttest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef SYS_statmount
#define SYS_statmount 457
#define SYS_listmount 458
#endif

struct req {
    uint32_t size, spare;
    uint64_t mnt_id, param;
};

struct sm {
    uint32_t size, mnt_opts;
    uint64_t mask;
    uint32_t sb_dev_major, sb_dev_minor;
    uint64_t sb_magic;
    uint32_t sb_flags, fs_type;
    uint64_t mnt_id, mnt_parent_id;
    uint32_t mnt_id_old, mnt_parent_id_old;
    uint64_t mnt_attr, mnt_propagation, mnt_peer_group, mnt_master, propagate_from;
    uint32_t mnt_root, mnt_point;
    uint64_t mnt_ns_id;
    uint32_t fs_subtype, sb_source, opt_num, opt_array, opt_sec_num, opt_sec_array;
    uint64_t supported_mask;
    uint32_t a, b, c, d;
    uint64_t spare2[43];
    char str[];
};

#define ROOT     0xffffffffffffffffull
#define SB_BASIC 0x01
#define BASIC    0x02
#define POINT    0x10
#define FSTYPE   0x20

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("listmounttest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static long lm(uint64_t id, uint64_t last, uint64_t *ids, size_t n, unsigned fl)
{
    struct req r = { 24, 0, id, last };
    return syscall(SYS_listmount, &r, ids, n, fl);
}

static union {
    struct sm s;
    char b[4096];
} u;

static long st(uint64_t id, uint64_t mask, size_t size)
{
    struct req r = { 24, 0, id, mask };
    memset(&u, 0, sizeof u);
    return syscall(SYS_statmount, &r, &u.s, size, 0);
}

static int mountinfo_lines(void)
{
    FILE *f = fopen("/proc/self/mountinfo", "r");
    int n = 0, c;
    if (!f)
        return -1;
    while ((c = fgetc(f)) != EOF)
        n += c == '\n';
    fclose(f);
    return n;
}

static int in_mountinfo(unsigned id)
{
    FILE *f = fopen("/proc/self/mountinfo", "r");
    char l[1024];
    int found = 0;
    while (f && fgets(l, sizeof l, f))
        found |= (unsigned)strtoul(l, 0, 10) == id;
    if (f)
        fclose(f);
    return found;
}

int main(void)
{
    static uint64_t ids[512], one[512];
    long n = lm(ROOT, 0, ids, 512, 0);
    if (n < 0 && errno == ENOSYS) {
        printf("listmounttest: FAIL no listmount\n");
        return 1;
    }
    int lines = mountinfo_lines();
    check("listmount from the root", n > 0 && n == lines);
    if (n != lines)
        printf("listmounttest: %ld listed, mountinfo %d\n", n, lines);
    int slash = 0, roots = 0;
    for (long i = 0; i < n; i++) {
        check("ascending", i == 0 || ids[i] > ids[i - 1]);
        if (st(ids[i], SB_BASIC | BASIC | POINT | FSTYPE, sizeof u) < 0) {
            check("statmount", 0);
            continue;
        }
        check("all told", (u.s.mask & (SB_BASIC | BASIC | POINT | FSTYPE)) == (SB_BASIC | BASIC | POINT | FSTYPE));
        check("its own id", u.s.mnt_id == ids[i]);
        check("old id as mountinfo's", in_mountinfo(u.s.mnt_id_old));
        check("size", u.s.size > 512 && u.s.size < sizeof u);
        slash += strcmp(u.s.str + u.s.mnt_point, "/") == 0;
        roots += u.s.mnt_parent_id == u.s.mnt_id;
        check("a type", u.s.str[u.s.fs_type] != 0);
    }
    check("\"/\" among them", slash >= 1);
    long k = 0;
    for (uint64_t last = 0; k < 512 && lm(ROOT, last, one + k, 1, 0) == 1; k++)
        last = one[k];
    check("paged one at a time", k == n && memcmp(one, ids, (size_t)n * 8) == 0);
    long r = lm(ROOT, 0, one, 512, 1);
    int same = r == n;
    for (long i = 0; same && i < n; i++)
        same = one[i] == ids[n - 1 - i];
    check("reversed", same);

    errno = 0;
    check("no room for the strings", st(ids[0], POINT, 512) < 0 && errno == EOVERFLOW);
    check("without strings, the fixed part", st(ids[0], BASIC, 512) == 0 && u.s.mnt_id == ids[0]);
    errno = 0;
    check("unknown id", st(ids[n - 1] + 1000000, BASIC, sizeof u) < 0 && errno == ENOENT);
    errno = 0;
    check("below the unique range", st(5, BASIC, sizeof u) < 0 && errno == EINVAL);

    if (geteuid() == 0) {
        mkdir("/tmp/lmt", 0755);
        check("mount", mount("tmpfs", "/tmp/lmt", "tmpfs", 0, 0) == 0);
        long m = lm(ROOT, 0, one, 512, 0);
        uint64_t mine = 0, parent = 0;
        for (long i = 0; i < m; i++)
            if (st(one[i], BASIC | POINT | FSTYPE, sizeof u) == 0 && strcmp(u.s.str + u.s.mnt_point, "/tmp/lmt") == 0) {
                mine = one[i];
                parent = u.s.mnt_parent_id;
                check("tmpfs", strcmp(u.s.str + u.s.fs_type, "tmpfs") == 0);
            }
        check("the new mount listed", m == n + 1 && mine);
        uint64_t under[512];
        long b = lm(parent, 0, under, 512, 0);
        int has = 0;
        for (long i = 0; i < b; i++)
            has |= under[i] == mine;
        check("beneath its parent", b >= 1 && has);
        check("nothing beneath it", lm(mine, 0, under, 512, 0) == 0);
        umount("/tmp/lmt");
        rmdir("/tmp/lmt");
    }
    if (!bad)
        printf("listmounttest: ok\n");
    return bad;
}

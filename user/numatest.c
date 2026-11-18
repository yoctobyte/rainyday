/* Rainyday: the NUMA policy calls on a machine of one node (as is the host
   this is checked on): set_mempolicy and get_mempolicy, mbind and the
   policy of a range, the masks cut to node 0, migrate_pages, move_pages,
   set_mempolicy_home_node; /sys/devices/system/node. Prints
   "numatest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#define MPOL_DEFAULT 0
#define MPOL_PREFERRED 1
#define MPOL_BIND 2
#define MPOL_INTERLEAVE 3
#define MPOL_LOCAL 4
#define MPOL_F_STATIC_NODES (1 << 15)
#define MPOL_F_RELATIVE_NODES (1 << 14)
#define MPOL_F_NODE 1
#define MPOL_F_ADDR 2
#define MPOL_F_MEMS_ALLOWED 4
#define MPOL_MF_STRICT 1
#define MPOL_MF_MOVE 2
#ifndef SYS_set_mempolicy_home_node
#define SYS_set_mempolicy_home_node 450
#endif

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("numatest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static long setp(int mode, unsigned long *mask, unsigned long maxnode)
{
    return syscall(SYS_set_mempolicy, mode, mask, maxnode);
}

static long getp(int *mode, unsigned long *mask, unsigned long maxnode, void *addr, int flags)
{
    return syscall(SYS_get_mempolicy, mode, mask, maxnode, addr, flags);
}

static int read_file(const char *path, char *buf, int n)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    int k = (int)read(fd, buf, n - 1);
    close(fd);
    buf[k > 0 ? k : 0] = 0;
    return k;
}

int main(void)
{
    unsigned long m[2];
    int mode = -1;

    /* the process's policy */
    m[0] = 7;
    check("default", getp(&mode, m, 65, 0, 0) == 0 && mode == MPOL_DEFAULT && m[0] == 0);
    check("allowed", getp(&mode, m, 65, 0, MPOL_F_MEMS_ALLOWED) == 0 && m[0] == 1);
    m[0] = 1;
    check("bind", setp(MPOL_BIND, m, 65) == 0 && getp(&mode, m, 65, 0, 0) == 0 && mode == MPOL_BIND &&
                  m[0] == 1);
    m[0] = 3;                           /* nodes 0 and 1: cut to node 0 */
    check("bind cut", setp(MPOL_BIND, m, 65) == 0 && getp(&mode, m, 65, 0, 0) == 0 && m[0] == 1);
    m[0] = 3;                           /* static: kept as given */
    check("interleave", setp(MPOL_INTERLEAVE | MPOL_F_STATIC_NODES, m, 65) == 0 &&
                        getp(&mode, m, 65, 0, 0) == 0 &&
                        mode == (MPOL_INTERLEAVE | MPOL_F_STATIC_NODES) && m[0] == 3);
    check("next node", getp(&mode, 0, 0, 0, MPOL_F_NODE) == 0 && mode == 0);
    m[0] = 2;                           /* node 1 alone: there is none */
    check("no such node", setp(MPOL_BIND, m, 65) == -1 && errno == EINVAL);
    check("bind empty", setp(MPOL_BIND, 0, 0) == -1 && errno == EINVAL);
    m[0] = 1;
    check("default with nodes", setp(MPOL_DEFAULT, m, 65) == -1 && errno == EINVAL);
    check("local with nodes", setp(MPOL_LOCAL, m, 65) == -1 && errno == EINVAL);
    check("bad mode", setp(9, 0, 0) == -1 && errno == EINVAL);
    check("both flags", setp(MPOL_BIND | MPOL_F_STATIC_NODES | MPOL_F_RELATIVE_NODES, m, 65) == -1 &&
                        errno == EINVAL);
    check("preferred none", setp(MPOL_PREFERRED, 0, 0) == 0 && getp(&mode, 0, 0, 0, 0) == 0 &&
                            mode == MPOL_LOCAL);
    check("preferred", setp(MPOL_PREFERRED, m, 65) == 0 && getp(&mode, m, 65, 0, 0) == 0 &&
                       mode == MPOL_PREFERRED && m[0] == 1);
    check("node not interleaving", getp(&mode, 0, 0, 0, MPOL_F_NODE) == -1 && errno == EINVAL);
    check("small mask", getp(&mode, m, 0, 0, 0) == -1 && errno == EINVAL);
    check("allowed and addr", getp(&mode, m, 65, 0, MPOL_F_MEMS_ALLOWED | MPOL_F_ADDR) == -1 &&
                              errno == EINVAL);
    check("addr without flag", getp(&mode, m, 65, m, 0) == -1 && errno == EINVAL);
    check("back to default", setp(MPOL_DEFAULT, 0, 0) == 0 && getp(&mode, m, 65, 0, 0) == 0 &&
                             mode == MPOL_DEFAULT && m[0] == 0);

    /* a range's policy */
    long P = 4096;
    char *a = mmap(0, 4 * P, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    m[0] = 1;
    check("mbind", syscall(SYS_mbind, a + P, 2 * P, MPOL_BIND, m, 65, 0) == 0);
    check("policy at", getp(&mode, m, 65, a + P, MPOL_F_ADDR) == 0 && mode == MPOL_BIND && m[0] == 1);
    check("policy beside", getp(&mode, m, 65, a, MPOL_F_ADDR) == 0 && mode == MPOL_DEFAULT && m[0] == 0);
    a[3 * P] = 1;
    check("node of page", getp(&mode, 0, 0, a + 3 * P, MPOL_F_ADDR | MPOL_F_NODE) == 0 && mode == 0);
    check("mbind unaligned", syscall(SYS_mbind, a + 1, P, MPOL_BIND, m, 65, 0) == -1 && errno == EINVAL);
    check("mbind flags", syscall(SYS_mbind, a, P, MPOL_BIND, m, 65, 64) == -1 && errno == EINVAL);
    m[0] = 1;
    check("mbind move", syscall(SYS_mbind, a, P, MPOL_BIND, m, 65, MPOL_MF_MOVE | MPOL_MF_STRICT) == 0);
    munmap(a + 3 * P, P);
    m[0] = 1;
    check("mbind hole", syscall(SYS_mbind, a, 4 * P, MPOL_BIND, m, 65, 0) == -1 && errno == EFAULT);
    check("addr unmapped", getp(&mode, 0, 0, a + 3 * P, MPOL_F_ADDR) == -1 && errno == EFAULT);
    check("home node", syscall(SYS_set_mempolicy_home_node, a + P, P, 0, 0) == 0);
    check("home node bad", syscall(SYS_set_mempolicy_home_node, a + P, P, 5, 0) == -1 && errno == EINVAL);
    char *b = mmap(0, 2 * P, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check("home node no policy", syscall(SYS_set_mempolicy_home_node, b, P, 0, 0) == -1 &&
                                 errno == ENOENT);
    check("mbind preferred", syscall(SYS_mbind, b, P, MPOL_PREFERRED, m, 65, 0) == 0);
    check("home node preferred", syscall(SYS_set_mempolicy_home_node, b, 2 * P, 0, 0) == -1 &&
                                 errno == EOPNOTSUPP);

    /* moving pages: there is nowhere to move them */
    m[0] = 1;
    unsigned long n0 = 1;
    check("migrate", syscall(SYS_migrate_pages, 0, 65, m, &n0) == 0);
    check("migrate no pid", syscall(SYS_migrate_pages, 999999, 65, m, &n0) == -1 && errno == ESRCH);
    a[0] = 1;
    void *pages[3] = { a, a + 2 * P, a + 3 * P };
    int st[3] = { 9, 9, 9 }, nodes[3] = { 0, 0, 0 };
    check("move query", syscall(SYS_move_pages, 0, 3, pages, 0, st, 0) == 0 && st[0] == 0 &&
                        st[1] == -ENOENT && st[2] == -EFAULT);
    check("move", syscall(SYS_move_pages, 0, 1, pages, nodes, st, MPOL_MF_MOVE) == 0 && st[0] == 0);
    nodes[0] = 1;
    check("move to none", syscall(SYS_move_pages, 0, 1, pages, nodes, st, MPOL_MF_MOVE) == -1 &&
                          errno == ENODEV);
    check("move flags", syscall(SYS_move_pages, 0, 1, pages, 0, st, 1) == -1 && errno == EINVAL);

    /* sysfs (mounted here if nothing has mounted it) */
    char buf[256];
    if (access("/sys/devices", F_OK) != 0) {
        mkdir("/sys", 0755);
        mount("sysfs", "/sys", "sysfs", 0, 0);
    }
    check("node online", read_file("/sys/devices/system/node/online", buf, sizeof buf) > 0 &&
                         strcmp(buf, "0\n") == 0);
    check("node meminfo", read_file("/sys/devices/system/node/node0/meminfo", buf, sizeof buf) > 0 &&
                          strncmp(buf, "Node 0 MemTotal:", 16) == 0);
    check("node distance", read_file("/sys/devices/system/node/node0/distance", buf, sizeof buf) > 0 &&
                           strcmp(buf, "10\n") == 0);
    check("cpu's node", access("/sys/devices/system/cpu/cpu0/node0", F_OK) == 0);

    if (!bad)
        printf("numatest: ok\n");
    return bad;
}

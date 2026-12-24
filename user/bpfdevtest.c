/* Rainyday: device programs on cgroups (ticket 0206): bpf(2)'s PROG_LOAD,
   ATTACH, QUERY, DETACH, GET_FD_BY_ID, OBJ_GET_INFO_BY_FD as runc uses them.
   A child in a cgroup whose program lets only /dev/null be used (and
   /dev/zero read): opens, mknod; a program on a cgroup above counts too
   (MULTI), its replacing and removal are felt at once; bad programs are
   refused, one that reads outside its context says no. Needs root and a
   cgroup2 mount (makes one). Prints "bpfdevtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
#define CHECK(c, what) do { if (!(c)) { int e_ = errno; printf("bpfdevtest: FAIL %s (errno %d)\n", what, e_); bad = 1; } } while (0)

struct insn { uint8_t code, regs; int16_t off; int32_t imm; };
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__      /* (bit-fields: the first is the high half there) */
#define I(c, d, s, o, i) { c, (d) << 4 | (s), o, i }
#else
#define I(c, d, s, o, i) { c, (d) | (s) << 4, o, i }
#endif
static long bpf(int cmd, void *a, unsigned n) { return syscall(SYS_bpf, cmd, a, n); }

static int load(const struct insn *p, int n)
{
    union { uint32_t w[32]; uint64_t q[16]; } a;
    memset(&a, 0, sizeof a);
    a.w[0] = 15, a.w[1] = (uint32_t)n;
    a.q[1] = (uint64_t)(unsigned long)p, a.q[2] = (uint64_t)(unsigned long)"GPL";
    memcpy(&a.w[12], "devs", 5);
    return (int)bpf(5, &a, 72);
}
#define LOAD(p) load(p, sizeof p / sizeof p[0])

static int put(int cmd, int cg, int prog, uint32_t flags, int old)
{
    uint32_t a[5] = { (uint32_t)cg, (uint32_t)prog, 6, flags, (uint32_t)old };
    return (int)bpf(cmd, a, sizeof a);
}

static int query(int cg, uint32_t *ids, uint32_t *flags)
{
    union { uint32_t w[8]; uint64_t q[4]; } a;
    memset(&a, 0, sizeof a);
    a.w[0] = (uint32_t)cg, a.w[1] = 6, a.q[2] = (uint64_t)(unsigned long)ids, a.w[6] = 8;
    if (bpf(16, &a, sizeof a) < 0)
        return -1;
    *flags = a.w[3];
    return (int)a.w[6];
}

static int op(const char *p, int fl)
{
    int fd = open(p, fl);
    if (fd < 0)
        return errno;
    close(fd);
    return 0;
}

/* what a process in the cgroup can do, a bit each */
static int in(const char *cg)
{
    int st;
    pid_t pid = fork();
    if (pid == 0) {
        char p[128];
        snprintf(p, sizeof p, "%s/cgroup.procs", cg);
        int fd = open(p, O_WRONLY);
        if (fd < 0 || write(fd, "0", 1) != 1)
            _exit(255);
        int r = 0;
        r |= op("/tmp/bd/null", O_RDWR) == 0;
        r |= (op("/tmp/bd/zero", O_RDONLY) == 0) << 1;
        r |= (op("/tmp/bd/zero", O_RDWR) == 0) << 2;
        r |= (op("/tmp/bd/full", O_RDONLY) == 0) << 3;
        r |= (op("/tmp/bd/full", O_RDONLY) == EPERM) << 4;
        r |= (mknod("/tmp/bd/new", S_IFCHR | 0600, makedev(1, 3)) == 0) << 5;
        r |= (mknod("/tmp/bd/fifo", S_IFIFO | 0600, 0) == 0) << 6;
        unlink("/tmp/bd/new"), unlink("/tmp/bd/fifo");
        _exit(r);
    }
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
#define ALL 0x6F

int main(void)
{
    /* as runc's: the type and access apart, then each rule */
    static const struct insn rules[] = {
        I(0x61, 2, 1, 0, 0), I(0x54, 2, 0, 0, 0xFFFF),          /* w2 = type */
        I(0x61, 3, 1, 0, 0), I(0x74, 3, 0, 0, 16),              /* w3 = access */
        I(0x61, 4, 1, 4, 0), I(0x61, 5, 1, 8, 0),               /* major, minor */
        I(0x55, 2, 0, 9, 2), I(0x55, 4, 0, 8, 1),               /* a character device, major 1 */
        I(0x55, 5, 0, 2, 3), I(0xB7, 0, 0, 0, 1), I(0x95, 0, 0, 0, 0),              /* minor 3: all */
        I(0x55, 5, 0, 4, 5), I(0xBC, 1, 3, 0, 0), I(0x54, 1, 0, 0, 2),              /* minor 5: reading only */
        I(0x5E, 1, 3, 1, 0), I(0x05, 0, 0, 2, 0),
        I(0xB7, 0, 0, 0, 0), I(0x95, 0, 0, 0, 0),
        I(0xB7, 0, 0, 0, 1), I(0x95, 0, 0, 0, 0),
    };
    static const struct insn yes[] = { I(0xB7, 0, 0, 0, 1), I(0x95, 0, 0, 0, 0) };
    static const struct insn stack[] = { I(0x18, 6, 0, 0, 7), I(0, 0, 0, 0, 1), I(0x7B, 10, 6, -8, 0),
        I(0x79, 7, 10, -8, 0), I(0x1F, 7, 6, 0, 0), I(0xB7, 0, 0, 0, 0), I(0x55, 7, 0, 1, 0), I(0xB7, 0, 0, 0, 1),
        I(0x95, 0, 0, 0, 0) };
    static const struct insn loop[] = { I(0xB7, 0, 0, 0, 1), I(0x05, 0, 0, -1, 0), I(0x95, 0, 0, 0, 0) };
    static const struct insn call[] = { I(0x85, 0, 0, 0, 9999), I(0x95, 0, 0, 0, 0) };
    static const struct insn map[] = { I(0x18, 1, 1, 0, 3), I(0, 0, 0, 0, 0), I(0xB7, 0, 0, 0, 1), I(0x95, 0, 0, 0, 0) };
    static const struct insn past[] = { I(0xB7, 0, 0, 0, 1), I(0x05, 0, 0, 5, 0), I(0x95, 0, 0, 0, 0) };
    static const struct insn noend[] = { I(0xB7, 0, 0, 0, 1) };
    static const struct insn wild[] = { I(0x61, 2, 1, 4096, 0), I(0xB7, 0, 0, 0, 1), I(0x95, 0, 0, 0, 0) };
    static const struct insn wild2[] = { I(0x18, 3, 0, 0, 0), I(0, 0, 0, 0, -30720), I(0x79, 2, 3, 0, 0), I(0xB7, 0, 0, 0, 1), I(0x95, 0, 0, 0, 0) };
    umask(0);
    mkdir("/tmp/cg", 0755), mkdir("/tmp/bd", 0755);
    CHECK(mount("cg", "/tmp/cg", "cgroup2", 0, 0) == 0 && mount("t", "/tmp/bd", "tmpfs", 0, 0) == 0, "mounts");
    CHECK(mknod("/tmp/bd/null", S_IFCHR | 0666, makedev(1, 3)) == 0 && mknod("/tmp/bd/zero", S_IFCHR | 0666, makedev(1, 5)) == 0 &&
          mknod("/tmp/bd/full", S_IFCHR | 0666, makedev(1, 7)) == 0, "nodes");
    CHECK(mkdir("/tmp/cg/a", 0755) == 0 && mkdir("/tmp/cg/a/b", 0755) == 0, "cgroups");
    int a = open("/tmp/cg/a", O_RDONLY | O_DIRECTORY), b = open("/tmp/cg/a/b", O_RDONLY | O_DIRECTORY);

    int r = LOAD(rules), y = LOAD(yes), s = LOAD(stack), w = LOAD(wild), w2 = LOAD(wild2);
    CHECK(r >= 0 && y >= 0 && s >= 0, "load");
    CHECK(LOAD(loop) < 0 && errno == EINVAL, "a loop refused");
    CHECK(LOAD(call) < 0 && errno == EINVAL, "a call of no helper refused");
    CHECK(LOAD(map) < 0 && errno == EBADF, "a map that is none refused");
    CHECK(LOAD(past) < 0 && errno == EINVAL, "a jump out refused");
    CHECK(LOAD(noend) < 0 && errno == EINVAL, "no end refused");
    if (r < 0)
        return 1;

    uint32_t ids[8], fl;
    CHECK(query(a, ids, &fl) == 0, "none there");
    CHECK(in("/tmp/cg/a/b") == ALL, "no program: all");
    CHECK(put(8, a, r, 6, r) < 0 && errno == ENOENT, "replace what is not there");
    CHECK(put(8, a, r, 2, 0) == 0, "attach");
    CHECK(put(8, a, r, 2, 0) < 0 && errno == EINVAL, "attach twice");
    CHECK(put(8, a, y, 0, 0) < 0 && errno == EPERM, "attach otherwise");
    CHECK(query(a, ids, &fl) == 1 && fl == 2, "query");
    uint32_t g[3] = { ids[0], 0, 0 };
    int again = (int)bpf(13, g, sizeof g);
    CHECK(again >= 0 && fcntl(again, F_GETFD) == FD_CLOEXEC, "descriptor by id");
    union { uint32_t w[60]; uint64_t q[30]; char c[240]; } inf;
    memset(&inf, 0, sizeof inf);
    union { uint32_t w[4]; uint64_t q[2]; } ia = { .w = { (uint32_t)again, sizeof inf } };
    ia.q[1] = (uint64_t)(unsigned long)&inf;
    CHECK(bpf(15, &ia, sizeof ia) == 0 && inf.w[0] == 15 && inf.w[1] == ids[0] && !strcmp(inf.c + 64, "devs"), "info");
    close(again);

    CHECK(in("/tmp/cg/a") == (1 | 2 | 16 | 32 | 64), "the rules hold");
    CHECK(in("/tmp/cg/a/b") == (1 | 2 | 16 | 32 | 64), "and below");
    CHECK(in("/tmp/cg") == ALL, "not above");
    CHECK(op("/tmp/bd/full", O_RDONLY) == 0, "not here");
    CHECK(put(8, b, y, 2, 0) == 0 && in("/tmp/cg/a/b") == (1 | 2 | 16 | 32 | 64), "one below cannot give more");
    CHECK(put(9, b, y, 0, 0) == 0, "detach below");
    CHECK(put(8, a, s, 6, r) == 0 && in("/tmp/cg/a") == ALL, "replaced: the stack, 64-bit numbers");
    CHECK(put(9, a, r, 0, 0) < 0 && errno == ENOENT, "detach what went");
    CHECK(put(8, a, w, 6, s) == 0 && (in("/tmp/cg/a") & 0x2F) == 0, "one that reads elsewhere says no");
    CHECK(put(8, a, w2, 6, w) == 0 && (in("/tmp/cg/a") & 0x2F) == 0, "a kernel address too");
    CHECK(put(9, a, w2, 0, 0) == 0 && in("/tmp/cg/a") == ALL, "detached: all");
    CHECK(put(8, a, r, 0, 0) == 0 && put(8, b, y, 0, 0) < 0 && errno == EPERM, "exclusive: none below");
    close(r);                           /* (the cgroup keeps it) */
    CHECK(in("/tmp/cg/a") == (1 | 2 | 16 | 32 | 64), "kept without its descriptor");
    pid_t pid = fork();
    if (pid == 0) {
        if (setgid(1000) || setuid(1000))
            _exit(1);
        _exit(LOAD(yes) < 0 && errno == EPERM ? 0 : 2);
    }
    int st;
    waitpid(pid, &st, 0);
    CHECK(st == 0, "not for a user");
    close(a), close(b);
    CHECK(rmdir("/tmp/cg/a/b") == 0 && rmdir("/tmp/cg/a") == 0, "cgroups gone");
    uint32_t next[2] = { ids[0] - 1, 0 };
    CHECK(bpf(11, next, sizeof next) < 0 || next[1] != ids[0], "and the program with it");
    umount("/tmp/cg"), umount("/tmp/bd");
    if (!bad)
        printf("bpfdevtest: ok\n");
    return bad;
}

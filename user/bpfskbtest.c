/* Rainyday: packet programs on cgroups (ticket 0206), as systemd's
   IPAddressAllow=, IPAddressDeny= and IPAccounting= use bpf(2): an address
   list in a longest-prefix trie, a counter in an array, a program that asks
   both (skb_load_bytes, map_lookup_elem, an atomic add). A child in the
   cgroup sends UDP and TCP over lo, IPv4 and IPv6: refused with EPERM by
   the egress program, not given by the ingress one, let through once its
   address is in the trie, counted. A socket keeps the cgroup it was made
   in, after that is removed too. The maps' own calls; what is refused.
   Needs root and a cgroup2 mount (makes one). Runs on Linux the same.
   Prints "bpfskbtest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
#define CHECK(c, what) do { if (!(c)) { int e_ = errno; printf("bpfskbtest: FAIL %s (errno %d)\n", what, e_); bad = 1; } } while (0)

struct insn { uint8_t code, regs; int16_t off; int32_t imm; };
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define I(c, d, s, o, i) { c, (d) << 4 | (s), o, i }
#else
#define I(c, d, s, o, i) { c, (d) | (s) << 4, o, i }
#endif
#define MAP(r, fd) I(0x18, r, 1, 0, fd), I(0, 0, 0, 0, 0)
#define EXIT I(0x95, 0, 0, 0, 0)
enum { EGRESS_T = 1, INGRESS_T = 0 };

static long bpf(int cmd, void *a, unsigned n) { return syscall(SYS_bpf, cmd, a, n); }

static int map_new(uint32_t type, uint32_t k, uint32_t v, uint32_t max, uint32_t flags)
{
    uint32_t a[18] = { type, k, v, max, flags };
    memcpy(a + 7, "list", 5);
    return (int)bpf(0, a, sizeof a);
}

static int map_op(int cmd, int fd, const void *k, void *v, uint64_t flags)
{
    union { uint32_t w[8]; uint64_t q[4]; } a;
    memset(&a, 0, sizeof a);
    a.w[0] = (uint32_t)fd, a.q[1] = (uint64_t)(unsigned long)k, a.q[2] = (uint64_t)(unsigned long)v, a.q[3] = flags;
    return (int)bpf(cmd, &a, sizeof a);
}

static int load(const struct insn *p, size_t n, uint32_t type)
{
    union { uint32_t w[32]; uint64_t q[16]; } a;
    memset(&a, 0, sizeof a);
    a.w[0] = type, a.w[1] = (uint32_t)n;
    a.q[1] = (uint64_t)(unsigned long)p, a.q[2] = (uint64_t)(unsigned long)"GPL";
    memcpy(&a.w[12], "skb", 4);
    return (int)bpf(5, &a, 72);
}
#define LOAD(p) load(p, sizeof p / sizeof p[0], 8)

static int attach(int cmd, int cg, int prog, uint32_t type)
{
    uint32_t a[5] = { (uint32_t)cg, (uint32_t)prog, type, cmd == 8 ? 2 : 0, 0 };
    return (int)bpf(cmd, a, sizeof a);
}

/* yes if the address at v4off (IPv4) or v6off is in the tries; each packet counted */
static int filter(int trie4, int trie6, int count, int v4off, int v6off)
{
#define LOOK(proto, trie, off, n) \
        I(0x55, 7, 0, 14, htons(proto)),        /* another protocol: on */ \
        I(0xBF, 1, 6, 0, 0), I(0xB4, 2, 0, 0, off), I(0xBF, 3, 10, 0, 0), I(0x07, 3, 0, 0, -(n)), I(0xB4, 4, 0, 0, n), \
        I(0x85, 0, 0, 0, 26),                   /* skb_load_bytes(ctx, off, fp - n, n) */ \
        MAP(1, trie), I(0xBF, 2, 10, 0, 0), I(0x07, 2, 0, 0, -(n) - 4), I(0x62, 2, 0, 0, (n) * 8), \
        I(0x85, 0, 0, 0, 1), I(0x15, 0, 0, 1, 0), I(0x44, 8, 0, 0, 1)
    struct insn p[] = {
        I(0xBF, 6, 1, 0, 0), I(0x61, 7, 6, 16, 0), I(0xB4, 8, 0, 0, 0),
        LOOK(0x0800, trie4, v4off, 4),
        LOOK(0x86DD, trie6, v6off, 16),
        /* count[0] += 1 */
        I(0xB7, 0, 0, 0, 0), I(0x63, 10, 0, -4, 0), I(0xBF, 2, 10, 0, 0), I(0x07, 2, 0, 0, -4), MAP(1, count),
        I(0x85, 0, 0, 0, 1), I(0x15, 0, 0, 2, 0), I(0xB7, 1, 0, 0, 1), I(0xDB, 0, 1, 0, 0),
        I(0xBF, 0, 8, 0, 0), EXIT,
    };
    return LOAD(p);
}

static void lo_up(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "lo");
    if (ioctl(s, SIOCGIFFLAGS, &r) == 0 && !(r.ifr_flags & IFF_UP)) {
        r.ifr_flags |= IFF_UP;
        ioctl(s, SIOCSIFFLAGS, &r);
    }
    close(s);
}

static union any { struct sockaddr sa; struct sockaddr_in in; struct sockaddr_in6 in6; } to4, to6;
static socklen_t alen(const union any *a) { return a->sa.sa_family == AF_INET ? sizeof a->in : sizeof a->in6; }

static int bound(int type, union any *a, int fam)
{
    memset(a, 0, sizeof *a);
    a->sa.sa_family = (sa_family_t)fam;
    if (fam == AF_INET)
        a->in.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    else
        a->in6.sin6_addr = in6addr_loopback;
    int s = socket(fam, type, 0);
    socklen_t n = alen(a);
    if (bind(s, &a->sa, n) || getsockname(s, &a->sa, &n) || (type == SOCK_STREAM && listen(s, 8))) {
        close(s);
        return -1;
    }
    return s;
}

/* 1: arrives, 0: does not, -errno: refused */
static int reaches(int from, int at, const union any *a)
{
    char b[8];
    struct pollfd p = { at, POLLIN, 0 };
    if (sendto(from, "x", 1, 0, &a->sa, alen(a)) != 1)
        return -errno;
    if (poll(&p, 1, 150) != 1)
        return 0;
    return recv(at, b, sizeof b, 0) == 1;
}

/* a TCP connection: 1 made, 0 not within 300 ms */
static int connects(const union any *a)
{
    int s = socket(a->sa.sa_family, SOCK_STREAM | SOCK_NONBLOCK, 0), e = 1;
    socklen_t n = sizeof e;
    struct pollfd p = { s, POLLOUT, 0 };
    int r = connect(s, &a->sa, alen(a));
    int up = r == 0 || (errno == EINPROGRESS && poll(&p, 1, 300) == 1 && !getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &n) && !e);
    close(s);
    return up;
}

int main(void)
{
    lo_up();
    mkdir("/tmp/bscg", 0755);
    if (mount("cgroup2", "/tmp/bscg", "cgroup2", 0, 0)) {
        printf("bpfskbtest: FAIL mount (errno %d)\n", errno);
        return 1;
    }
    CHECK(mkdir("/tmp/bscg/net", 0755) == 0, "a cgroup");
    int cg = open("/tmp/bscg/net", O_RDONLY | O_DIRECTORY);

    /* the maps */
    struct { uint32_t len; uint8_t a[4]; } k4 = { 8, { 127 } }, q4 = { 32, { 127, 9, 9, 9 } };
    struct { uint32_t len; uint8_t a[16]; } k6 = { 128, { [15] = 1 } };
    uint64_t v = 7, got = 0;
    uint32_t zero = 0, one = 1;
    int t4 = map_new(11, 8, 8, 4, 1), t6 = map_new(11, 20, 8, 4, 1), cnt = map_new(2, 4, 8, 1, 0);
    CHECK(t4 >= 0 && t6 >= 0 && cnt >= 0, "two tries and an array");
    CHECK(map_op(2, t4, &k4, &v, 0) == 0 && map_op(1, t4, &q4, &got, 0) == 0 && got == 7, "127.0.0.0/8 holds 127.9.9.9");
    struct { uint32_t len; uint8_t a[4]; } n4 = { 15, { 127, 8 } };
    v = 9;
    CHECK(map_op(2, t4, &n4, &v, 0) == 0 && map_op(1, t4, &q4, &got, 0) == 0 && got == 9, "the longer prefix, 127.8.0.0/15, first");
    CHECK(map_op(2, t4, &n4, &v, 1) == -1 && errno == EEXIST, "BPF_NOEXIST on one there: EEXIST");
    CHECK(map_op(3, t4, &n4, 0, 0) == 0 && map_op(1, t4, &q4, &got, 0) == 0 && got == 7, "deleted: the shorter again");
    CHECK(map_op(3, t4, &k4, 0, 0) == 0 && map_op(1, t4, &q4, &got, 0) == -1 && errno == ENOENT, "none left: ENOENT");
    CHECK(map_op(1, cnt, &zero, &got, 0) == 0 && got == 0, "an array's entry is there from the start");
    CHECK(map_op(1, cnt, &one, &got, 0) == -1 && errno == ENOENT && map_op(2, cnt, &one, &v, 0) == -1 && errno == E2BIG, "past its end");
    CHECK(map_new(11, 8, 8, 4, 0) == -1 && errno == EINVAL, "a trie without NO_PREALLOC: EINVAL");

    /* what the probes ask, and what is refused */
    struct insn yes[] = { I(0xB7, 0, 0, 0, 1), EXIT }, no[] = { I(0xB7, 0, 0, 0, 0), EXIT };
    int py = LOAD(yes), pn = LOAD(no);
    CHECK(py >= 0 && pn >= 0, "packet programs taken");
    CHECK(attach(8, -1, -1, EGRESS_T) == -1 && errno == EBADF, "attach of nothing to nothing: EBADF");
    CHECK(attach(8, cg, py, 6) == -1 && errno == EINVAL, "a packet program as a device program: EINVAL");
    struct insn nomap[] = { MAP(1, 999), I(0xB7, 0, 0, 0, 1), EXIT };
    CHECK(LOAD(nomap) == -1 && errno == EBADF, "a map that is none: EBADF");
    struct insn call[] = { I(0x85, 0, 0, 0, 9999), I(0xB7, 0, 0, 0, 1), EXIT };
    CHECK(LOAD(call) == -1 && errno == EINVAL, "a helper there is not: EINVAL");

    int out = filter(t4, t6, cnt, 16, 24), in = filter(t4, t6, cnt, 12, 8);
    CHECK(out >= 0 && in >= 0, "the filters taken");

    int u4 = bound(SOCK_DGRAM, &to4, AF_INET), u6 = bound(SOCK_DGRAM, &to6, AF_INET6);
    CHECK(u4 >= 0, "a UDP socket");
    int out4 = socket(AF_INET, SOCK_DGRAM, 0);  /* (made outside: stays outside's) */
    CHECK(reaches(out4, u4, &to4) == 1, "before: it arrives");
    CHECK(attach(8, cg, out, EGRESS_T) == 0, "the egress program attached");
    pid_t pid = fork();
    if (pid == 0) {
        int fd = open("/tmp/bscg/net/cgroup.procs", O_WRONLY);
        if (write(fd, "0", 1) != 1)
            _exit(1);
        int i4 = socket(AF_INET, SOCK_DGRAM, 0), i6 = socket(AF_INET6, SOCK_DGRAM, 0);
        union any l4;
        int tl = bound(SOCK_STREAM, &l4, AF_INET);
        CHECK(tl >= 0, "a listener");
        CHECK(reaches(i4, u4, &to4) == -EPERM, "not in the trie: EPERM");
        CHECK(reaches(out4, u4, &to4) == 1, "a socket from outside the cgroup sends");
        CHECK(!connects(&l4), "TCP: no connection");
        k4.len = 8;
        CHECK(map_op(2, t4, &k4, &v, 0) == 0, "127.0.0.0/8 let through");
        CHECK(reaches(i4, u4, &to4) == 1, "now it arrives");
        CHECK(connects(&l4), "TCP: connected");
        if (u6 >= 0) {
            CHECK(reaches(i6, u6, &to6) == -EPERM, "IPv6: not in its trie: EPERM");
            CHECK(map_op(2, t6, &k6, &v, 0) == 0 && reaches(i6, u6, &to6) == 1, "::1 let through: arrives");
        }
        CHECK(map_op(1, cnt, &zero, &got, 0) == 0 && got >= 5, "the packets counted");

        /* the way in */
        CHECK(attach(9, cg, out, EGRESS_T) == 0, "the egress program taken off");
        union any m4;
        int mine = bound(SOCK_DGRAM, &m4, AF_INET);
        CHECK(attach(8, cg, in, INGRESS_T) == 0, "the ingress program attached");
        CHECK(reaches(out4, mine, &m4) == 1, "in: from 127.0.0.1, in the trie: arrives");
        CHECK(map_op(3, t4, &k4, 0, 0) == 0 && reaches(out4, mine, &m4) == 0, "in: no longer in it: sent, never there");
        CHECK(reaches(out4, u4, &to4) == 1, "a socket outside gets its own");
        CHECK(!connects(&l4), "TCP in: no connection");
        CHECK(attach(9, cg, in, INGRESS_T) == 0, "the ingress program taken off");

        /* a read outside everything, at an entry's end, of a field not here: no */
        struct insn wild[] = { I(0x18, 1, 0, 0, 0x12345678), I(0, 0, 0, 0, 0), I(0x79, 0, 1, 0, 0), I(0xB7, 0, 0, 0, 1), EXIT };
        int w = LOAD(wild);
        if (w >= 0) {                   /* (Linux refuses it here already) */
            CHECK(attach(8, cg, w, EGRESS_T) == 0 && reaches(i4, u4, &to4) == -EPERM, "a wild read: no");
            attach(9, cg, w, EGRESS_T);
        }
        struct insn past[] = { I(0x62, 10, 0, -4, 0), I(0xBF, 2, 10, 0, 0), I(0x07, 2, 0, 0, -4), MAP(1, cnt), I(0x85, 0, 0, 0, 1),
                               I(0x15, 0, 0, 1, 0), I(0x79, 0, 0, 8, 0), I(0xB7, 0, 0, 0, 1), EXIT };
        w = LOAD(past);
        if (w >= 0) {
            CHECK(attach(8, cg, w, EGRESS_T) == 0 && reaches(i4, u4, &to4) == -EPERM, "a read past a map's value: no");
            attach(9, cg, w, EGRESS_T);
        }
        CHECK(reaches(i4, u4, &to4) == 1, "all taken off: arrives");
        fflush(stdout);
        _exit(bad);
    }
    int st;
    waitpid(pid, &st, 0);
    if (st)
        bad = 1;

    /* a socket made in the cgroup, handed out, the cgroup removed: its rules stay */
    int pair[2];
    socketpair(AF_UNIX, SOCK_DGRAM, 0, pair);
    CHECK(attach(8, cg, pn, EGRESS_T) == 0, "a program that says no");
    pid = fork();
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } c;
    char x = 0;
    struct iovec iov = { &x, 1 };
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = &c, .msg_controllen = sizeof c };
    if (pid == 0) {
        int fd = open("/tmp/bscg/net/cgroup.procs", O_WRONLY);
        if (write(fd, "0", 1) != 1)
            _exit(1);
        int s = socket(AF_INET, SOCK_DGRAM, 0);
        c.h.cmsg_level = SOL_SOCKET, c.h.cmsg_type = SCM_RIGHTS, c.h.cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(&c.h), &s, sizeof s);
        _exit(sendmsg(pair[0], &m, 0) != 1);
    }
    waitpid(pid, &st, 0);
    int s = -1;
    if (recvmsg(pair[1], &m, 0) == 1)
        memcpy(&s, CMSG_DATA(&c.h), sizeof s);
    CHECK(s >= 0 && reaches(s, u4, &to4) == -EPERM, "a socket made in the cgroup: its rules, wherever it is used");
    close(cg);
    CHECK(rmdir("/tmp/bscg/net") == 0, "the cgroup removed");
    CHECK(reaches(s, u4, &to4) == -EPERM, "its rules stay with the socket");
    close(s);
    CHECK(reaches(out4, u4, &to4) == 1, "at the end: outside, it arrives");
    umount("/tmp/bscg");
    if (!bad)
        printf("bpfskbtest: ok\n");
    return bad;
}

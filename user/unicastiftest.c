/* Rainyday: IP_UNICAST_IF and IPV6_UNICAST_IF (systemd-resolved asks for the
   first): two dummy interfaces on one subnet, and a datagram leaves by the
   one the option names, with its address; not where the socket is bound to
   another, IP_PKTINFO says another, or it goes to a group; TCP looks at
   neither. Root. "unicastiftest: ok". The same on Linux. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <linux/if_addr.h>
#include <linux/if_link.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#define UIF4 50                         /* IP_UNICAST_IF, IPV6_UNICAST_IF */
#define UIF6 76

static int bad, nl, ix[2];
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("unicastiftest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

static uint8_t req[1024];
static size_t rlen;

static void *start(int type, int flags, size_t hdr)
{
    memset(req, 0, sizeof req);
    struct nlmsghdr *h = (void *)req;
    h->nlmsg_type = (uint16_t)type;
    h->nlmsg_flags = (uint16_t)(NLM_F_REQUEST | flags);
    rlen = NLMSG_LENGTH(hdr);
    return NLMSG_DATA(h);
}

static void put(int type, const void *v, size_t n)
{
    struct rtattr *a = (void *)(req + NLMSG_ALIGN(rlen));
    a->rta_type = (uint16_t)type;
    a->rta_len = (uint16_t)RTA_LENGTH(n);
    memcpy(RTA_DATA(a), v, n);
    rlen = NLMSG_ALIGN(rlen) + RTA_ALIGN(a->rta_len);
}
static void a32(int type, uint32_t v) { put(type, &v, 4); }

static int go(void)
{
    struct nlmsghdr *h = (void *)req;
    h->nlmsg_len = (uint32_t)rlen;
    h->nlmsg_flags |= NLM_F_ACK;
    if (send(nl, req, rlen, 0) < 0)
        return -errno;
    uint8_t b[4096];
    ssize_t n = recv(nl, b, sizeof b, 0);
    h = (void *)b;
    return n < (ssize_t)sizeof *h || h->nlmsg_type != NLMSG_ERROR ? -999 : ((struct nlmsgerr *)NLMSG_DATA(h))->error;
}

static int fam(const char *a) { return strchr(a, ':') ? AF_INET6 : AF_INET; }
static int put_ip(int type, const char *a)
{
    uint8_t v[16];
    inet_pton(fam(a), a, v);
    put(type, v, fam(a) == AF_INET6 ? 16 : 4);
    return fam(a);
}

static int addr(int ix, const char *a, int plen)
{
    struct ifaddrmsg *m = start(RTM_NEWADDR, NLM_F_CREATE, sizeof *m);
    m->ifa_family = (uint8_t)fam(a);
    m->ifa_prefixlen = (uint8_t)plen;
    m->ifa_index = (uint32_t)ix;
    put_ip(IFA_LOCAL, a);
    if (fam(a) == AF_INET6)
        a32(IFA_FLAGS, IFA_F_NODAD);
    return go();
}

static int dummy(const char *name)
{
    struct ifinfomsg *m = start(RTM_NEWLINK, NLM_F_CREATE | NLM_F_EXCL, sizeof *m);
    m->ifi_flags = IFF_UP, m->ifi_change = IFF_UP;
    put(IFLA_IFNAME, name, strlen(name) + 1);
    size_t at = NLMSG_ALIGN(rlen);
    put(IFLA_LINKINFO, "", 0);
    put(IFLA_INFO_KIND, "dummy", 5);
    ((struct rtattr *)(req + at))->rta_len = (uint16_t)(rlen - at);
    return go();
}

/* packets sent by an interface so far */
static uint64_t sent(int i)
{
    static uint8_t b[16384];
    struct ifinfomsg *m = start(RTM_GETLINK, 0, sizeof *m);
    m->ifi_index = ix[i];
    ((struct nlmsghdr *)req)->nlmsg_len = (uint32_t)rlen;
    send(nl, req, rlen, 0);
    ssize_t n = recv(nl, b, sizeof b, 0);
    struct nlmsghdr *h = (void *)b;
    int l = n > 0 ? (int)IFLA_PAYLOAD(h) : 0;
    for (struct rtattr *a = IFLA_RTA((struct ifinfomsg *)NLMSG_DATA(h)); RTA_OK(a, l); a = RTA_NEXT(a, l))
        if (a->rta_type == IFLA_STATS64) {
            struct rtnl_link_stats64 s;
            memcpy(&s, RTA_DATA(a), sizeof s);
            return s.tx_packets;
        }
    return 0;
}

static socklen_t to(struct sockaddr_storage *a, const char *ip)
{
    memset(a, 0, sizeof *a);
    a->ss_family = (sa_family_t)fam(ip);
    if (fam(ip) == AF_INET6) {
        struct sockaddr_in6 *v6 = (void *)a;
        v6->sin6_port = htons(53);
        inet_pton(AF_INET6, ip, &v6->sin6_addr);
        return sizeof *v6;
    }
    struct sockaddr_in *v4 = (void *)a;
    v4->sin_port = htons(53);
    inet_pton(AF_INET, ip, &v4->sin_addr);
    return sizeof *v4;
}

static int set(int s, int level, int index)
{
    uint32_t v = htonl((uint32_t)index);
    return setsockopt(s, level, level == IPPROTO_IP ? UIF4 : UIF6, &v, 4);
}

/* which of the two a datagram of s's to ip leaves by; -1: none */
static int by(int s, const char *ip)
{
    struct sockaddr_storage a;
    socklen_t n = to(&a, ip);
    uint64_t was[2] = { sent(0), sent(1) };
    if (sendto(s, "x", 1, 0, (void *)&a, n) != 1)
        return -1;
    int k0 = sent(0) != was[0], k1 = sent(1) != was[1];
    return k0 == k1 ? -2 : k1;
}

/* the source address a connected socket has */
static const char *source(int s, const char *ip)
{
    static char t[64];
    struct sockaddr_storage a;
    socklen_t n = to(&a, ip);
    if (connect(s, (void *)&a, n) && errno != EINPROGRESS)
        return strerror(errno);
    n = sizeof a;
    getsockname(s, (void *)&a, &n);
    inet_ntop(a.ss_family, a.ss_family == AF_INET6 ? (void *)&((struct sockaddr_in6 *)&a)->sin6_addr
                                                   : (void *)&((struct sockaddr_in *)&a)->sin_addr, t, sizeof t);
    return t;
}

static void family(int f)
{
    int level = f == AF_INET6 ? IPPROTO_IPV6 : IPPROTO_IP, opt = f == AF_INET6 ? UIF6 : UIF4, v6 = f == AF_INET6;
    const char *peer = v6 ? "fd00:99::77" : "10.99.0.77";
    const char *mine[2] = { v6 ? "fd00:99::1" : "10.99.0.1", v6 ? "fd00:99::2" : "10.99.0.2" };
    int s = socket(f, SOCK_DGRAM, 0), n = v6 ? 6 : 4;
    uint32_t v = 7;
    socklen_t l = 4;
    CHECK(getsockopt(s, level, opt, &v, &l) == 0 && v == 0 && l == 4, "IPv%d: 0 at first: %u", n, v);
    CHECK(set(s, level, 9999) == -1 && errno == EADDRNOTAVAIL, "IPv%d: no such interface", n);
    CHECK(setsockopt(s, level, opt, &v, 2) == -1 && errno == EINVAL, "IPv%d: two bytes", n);
    for (int i = 1; i >= 0; i--) {
        CHECK(set(s, level, ix[i]) == 0, "IPv%d: set", n);
        CHECK(getsockopt(s, level, opt, &v, &l) == 0 && ntohl(v) == (uint32_t)ix[i], "IPv%d: read back %x", n, v);
        int k = by(s, peer);
        CHECK(k == i, "IPv%d: sent by %d, wanted %d", n, k, i);
        int c = socket(f, SOCK_DGRAM, 0);
        set(c, level, ix[i]);
        const char *a = source(c, peer);
        CHECK(!strcmp(a, mine[i]), "IPv%d: connected from %s, wanted %s", n, a, mine[i]);
        uint64_t was = sent(i);
        CHECK(send(c, "x", 1, 0) == 1 && sent(i) == was + 1, "IPv%d: connected, sent by the other", n);
        close(c);
    }
    CHECK(set(s, level, 0) == 0 && getsockopt(s, level, opt, &v, &l) == 0 && v == 0, "IPv%d: cleared", n);
    int plain = by(s, peer);
    CHECK(plain >= 0, "IPv%d: sent with none: %d", n, plain);

    /* a group's datagram has an option of its own */
    set(s, level, ix[0]);
    if (v6)
        setsockopt(s, IPPROTO_IPV6, IPV6_MULTICAST_IF, &ix[1], 4);
    else
        setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, &(struct ip_mreqn){ .imr_ifindex = ix[1] }, sizeof(struct ip_mreqn));
    int k = by(s, v6 ? "ff05::7777" : "239.7.7.7");
    CHECK(k == 1, "IPv%d: a group's by %d", n, k);

    /* IP_PKTINFO's before it */
    struct sockaddr_storage a;
    char c[64] = { 0 };
    struct iovec io = { "x", 1 };
    struct msghdr m = { .msg_name = &a, .msg_namelen = to(&a, peer), .msg_iov = &io, .msg_iovlen = 1, .msg_control = c };
    m.msg_controllen = v6 ? CMSG_SPACE(sizeof(struct in6_pktinfo)) : CMSG_SPACE(sizeof(struct in_pktinfo));
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    h->cmsg_level = level, h->cmsg_type = v6 ? IPV6_PKTINFO : IP_PKTINFO;
    if (v6) {
        struct in6_pktinfo p = { .ipi6_ifindex = (unsigned)ix[1] };
        h->cmsg_len = CMSG_LEN(sizeof p), memcpy(CMSG_DATA(h), &p, sizeof p);
    } else {
        struct in_pktinfo p = { .ipi_ifindex = ix[1] };
        h->cmsg_len = CMSG_LEN(sizeof p), memcpy(CMSG_DATA(h), &p, sizeof p);
    }
    uint64_t was = sent(1);
    CHECK(sendmsg(s, &m, 0) == 1 && sent(1) == was + 1, "IPv%d: IP_PKTINFO's not first", n);

    /* bound to a device: that one, and the option no more */
    CHECK(setsockopt(s, SOL_SOCKET, SO_BINDTODEVICE, "ucif1", 6) == 0, "IPv%d: bound", n);
    k = by(s, peer);
    CHECK(k == 1, "IPv%d: bound, sent by %d", n, k);
    CHECK(set(s, level, ix[1]) == -1 && errno == EINVAL, "IPv%d: set while bound", n);
    CHECK(set(s, level, 0) == 0, "IPv%d: cleared while bound", n);
    close(s);

    /* TCP takes it, and goes where it would have gone */
    int t = socket(f, SOCK_STREAM | SOCK_NONBLOCK, 0);
    CHECK(set(t, level, ix[!plain]) == 0, "IPv%d: set for TCP", n);
    const char *w = source(t, peer);
    CHECK(!strcmp(w, mine[plain == 1]), "IPv%d: TCP from %s, wanted %s", n, w, mine[plain == 1]);
    close(t);
}

int main(void)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    if (unshare(CLONE_NEWNET))
        printf("unicastiftest: (no namespace of its own: errno %d)\n", errno);
    nl = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    for (int i = 0; i < 2; i++) {
        char d[8], a[24];
        snprintf(d, sizeof d, "ucif%d", i);
        int e = dummy(d);
        CHECK(e == 0, "a dummy interface: %d", e);
        ix[i] = (int)if_nametoindex(d);
        snprintf(a, sizeof a, "10.99.0.%d", i + 1);
        e = addr(ix[i], a, 24);
        snprintf(a, sizeof a, "fd00:99::%d", i + 1);
        int e6 = addr(ix[i], a, 64);
        CHECK(e == 0 && e6 == 0, "addresses: %d %d", e, e6);
    }
    usleep(100000);
    family(AF_INET);
    family(AF_INET6);
    if (!bad)
        printf("unicastiftest: ok\n");
    return bad;
}

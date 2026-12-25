/* Rainyday: a route's own metrics (ip route ... mtu, advmss, hoplimit), IPv4
   and IPv6: what goes by it is cut to its MTU, or EMSGSIZE when it may not
   be; IP_MTU and IPV6_MTU say so; a SYN offers the MSS that follows, or
   advmss; the TTL of what names none. Shown by ip route and ip route get.
   On Rainyday also: what is not done (several gateways, a TOS, other
   metrics) is refused, not dropped. Root. "routemtutest: ok". The rest the
   same on Linux. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_addr.h>
#include <linux/if_tun.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/tcp.h>
#include <sys/utsname.h>
#include <unistd.h>

static int bad, nl, fa, ia;
#ifndef IPV6_MTU_DISCOVER               /* (pxx's netinet/in.h) */
#define IPV6_MTU_DISCOVER 23
#endif
#ifndef IPV6_MTU
#define IPV6_MTU 24
#endif
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("routemtutest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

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

struct way { const char *dst; int plen; uint32_t mtu, advmss, hops, other; int tos, multi; };
static int route(struct way w)
{
    struct rtmsg *r = start(RTM_NEWROUTE, NLM_F_CREATE | NLM_F_EXCL, sizeof *r);
    r->rtm_family = (uint8_t)fam(w.dst);
    r->rtm_dst_len = (uint8_t)w.plen;
    r->rtm_table = RT_TABLE_MAIN;
    r->rtm_type = RTN_UNICAST;
    r->rtm_protocol = RTPROT_STATIC;
    r->rtm_scope = fam(w.dst) == AF_INET ? RT_SCOPE_LINK : 0;
    r->rtm_tos = (uint8_t)w.tos;
    put_ip(RTA_DST, w.dst);
    if (w.multi) {
        struct rtnexthop h[2] = { { .rtnh_len = sizeof *h, .rtnh_ifindex = ia }, { .rtnh_len = sizeof *h, .rtnh_ifindex = ia } };
        put(RTA_MULTIPATH, h, sizeof h);
    } else {
        a32(RTA_OIF, (uint32_t)ia);
    }
    if (w.mtu || w.advmss || w.hops || w.other) {
        size_t at = NLMSG_ALIGN(rlen);
        put(RTA_METRICS, "", 0);
        if (w.mtu)
            a32(RTAX_MTU, w.mtu);
        if (w.advmss)
            a32(RTAX_ADVMSS, w.advmss);
        if (w.hops)
            a32(RTAX_HOPLIMIT, w.hops);
        if (w.other)
            a32(RTAX_INITCWND, w.other);
        ((struct rtattr *)(req + at))->rta_len = (uint16_t)(rlen - at);
    }
    return go();
}

/* a route message's metrics: "mtu advmss hoplimit" */
static const char *metrics(struct nlmsghdr *h)
{
    static char t[64];
    uint32_t v[RTAX_MAX + 1] = { 0 };
    int l = (int)RTM_PAYLOAD(h);
    for (struct rtattr *a = RTM_RTA((struct rtmsg *)NLMSG_DATA(h)); RTA_OK(a, l); a = RTA_NEXT(a, l)) {
        int k = (int)RTA_PAYLOAD(a);
        if ((a->rta_type & 0x3fff) != RTA_METRICS)
            continue;
        for (struct rtattr *m = RTA_DATA(a); RTA_OK(m, k); m = RTA_NEXT(m, k))
            if (m->rta_type <= RTAX_MAX && RTA_PAYLOAD(m) == 4)
                memcpy(&v[m->rta_type], RTA_DATA(m), 4);
    }
    snprintf(t, sizeof t, "%u %u %u", v[RTAX_MTU], v[RTAX_ADVMSS], v[RTAX_HOPLIMIT]);
    return t;
}

static const char *get(const char *dst)
{
    static uint8_t b[8192];
    struct rtmsg *r = start(RTM_GETROUTE, 0, sizeof *r);
    r->rtm_family = (uint8_t)fam(dst);
    r->rtm_dst_len = fam(dst) == AF_INET ? 32 : 128;
    put_ip(RTA_DST, dst);
    ((struct nlmsghdr *)req)->nlmsg_len = (uint32_t)rlen;
    send(nl, req, rlen, 0);
    ssize_t n = recv(nl, b, sizeof b, 0);
    return n > 0 && ((struct nlmsghdr *)b)->nlmsg_type == RTM_NEWROUTE ? metrics((void *)b) : "?";
}

/* the listed route to dst/plen */
static const char *shown(const char *dst, int plen)
{
    static char got[64];
    uint8_t want[16];
    inet_pton(fam(dst), dst, want);
    struct rtmsg *r = start(RTM_GETROUTE, NLM_F_DUMP, sizeof *r);
    r->rtm_family = (uint8_t)fam(dst);
    ((struct nlmsghdr *)req)->nlmsg_len = (uint32_t)rlen;
    send(nl, req, rlen, 0);
    strcpy(got, "not there");
    for (;;) {
        static uint8_t b[32768];
        ssize_t n = recv(nl, b, sizeof b, 0);
        if (n <= 0)
            return got;
        for (struct nlmsghdr *h = (void *)b; NLMSG_OK(h, (size_t)n); h = NLMSG_NEXT(h, n)) {
            if (h->nlmsg_type != RTM_NEWROUTE)
                return got;
            r = NLMSG_DATA(h);
            int l = (int)RTM_PAYLOAD(h);
            for (struct rtattr *a = RTM_RTA(r); RTA_OK(a, l); a = RTA_NEXT(a, l))
                if (a->rta_type == RTA_DST && r->rtm_dst_len == plen && !memcmp(RTA_DATA(a), want, RTA_PAYLOAD(a)))
                    strcpy(got, metrics(h));
        }
    }
}

static void is(const char *what, const char *got, const char *want)
{
    if (strcmp(got, want) == 0)
        return;
    printf("routemtutest: FAIL %s: \"%s\", wanted \"%s\"\n", what, got, want);
    bad = 1;
}

static socklen_t sa(struct sockaddr_storage *a, const char *ip)
{
    memset(a, 0, sizeof *a);
    a->ss_family = (sa_family_t)fam(ip);
    if (fam(ip) == AF_INET) {
        ((struct sockaddr_in *)a)->sin_port = htons(9);
        inet_pton(AF_INET, ip, &((struct sockaddr_in *)a)->sin_addr);
        return sizeof(struct sockaddr_in);
    }
    ((struct sockaddr_in6 *)a)->sin6_port = htons(9);
    inet_pton(AF_INET6, ip, &((struct sockaddr_in6 *)a)->sin6_addr);
    return sizeof(struct sockaddr_in6);
}

static uint8_t p[4096];
/* the next packet of protocol proto (44: an IPv6 fragment) out of ra0: its length, or 0 */
static int packet(int proto)
{
    struct pollfd q = { .fd = fa, .events = POLLIN };
    while (poll(&q, 1, 300) > 0) {
        int n = (int)read(fa, p, sizeof p);
        if (n > 0 && (p[0] >> 4 == 4 ? p[9] : p[6]) == proto)
            return n;
    }
    return 0;
}

/* a connected UDP socket; dont: may not be cut */
static int udp(const char *dst, int dont)
{
    struct sockaddr_storage a;
    socklen_t l = sa(&a, dst);
    int s = socket(fam(dst), SOCK_DGRAM, 0), v = dont ? IP_PMTUDISC_DO : IP_PMTUDISC_DONT;
    setsockopt(s, fam(dst) == AF_INET ? IPPROTO_IP : IPPROTO_IPV6, fam(dst) == AF_INET ? IP_MTU_DISCOVER : IPV6_MTU_DISCOVER, &v, sizeof v);
    CHECK(connect(s, (void *)&a, l) == 0, "connect to %s", dst);
    return s;
}

static int path(int s, int six)
{
    int v = -1;
    socklen_t l = sizeof v;
    return getsockopt(s, six ? IPPROTO_IPV6 : IPPROTO_IP, six ? IPV6_MTU : IP_MTU, &v, &l) ? -errno : v;
}

/* net.ipv6.conf.NAME.hop_limit, read (v 0) or written; -errno */
static int hop_limit(const char *name, int v)
{
    char f[80], b[16] = "";
    snprintf(f, sizeof f, "/proc/sys/net/ipv6/conf/%s/hop_limit", name);
    int fd = open(f, v ? O_WRONLY : O_RDONLY), n;
    if (fd < 0)
        return -errno;
    n = v ? (int)write(fd, b, (size_t)snprintf(b, sizeof b, "%d", v)) : (int)read(fd, b, sizeof b - 1);
    n = n < 0 ? -errno : v ? v : atoi(b);
    close(fd);
    return n;
}

/* the hop limit a UDP packet of ours to dst has; *opt: IPV6_UNICAST_HOPS as read */
static int hops_to(const char *dst, int *opt)
{
    int s = udp(dst, 0);
    socklen_t l = sizeof *opt;
    getsockopt(s, IPPROTO_IPV6, IPV6_UNICAST_HOPS, opt, &l);
    int n = send(s, "x", 1, 0) == 1 && packet(17) ? p[7] : -1;
    close(s);
    return n;
}

/* the MSS its SYN offers; *ttl */
static int syn(const char *dst, int *ttl)
{
    struct sockaddr_storage a;
    socklen_t l = sa(&a, dst);
    int s = socket(fam(dst), SOCK_STREAM | SOCK_NONBLOCK, 0);
    connect(s, (void *)&a, l);
    int n = packet(6), six = p[0] >> 4 == 6, at = (six ? 40 : (p[0] & 15) * 4) + 20;
    close(s);
    *ttl = six ? p[7] : p[8];
    for (; at + 3 < n && p[at]; at += p[at] == 1 ? 1 : p[at + 1] ? p[at + 1] : 60)
        if (p[at] == 2)
            return p[at + 2] << 8 | p[at + 3];
    return n ? -1 : 0;
}

int main(void)
{
    static char big[2000];
    int s, n, ttl, sum = 0, most = 0;
    if (unshare(CLONE_NEWNET))
        CHECK(0, "a network namespace");
    nl = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    fa = open("/dev/net/tun", O_RDWR);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "ra0");
    r.ifr_flags = IFF_TUN | IFF_NO_PI;
    CHECK(ioctl(fa, TUNSETIFF, &r) == 0, "a TUN");
    ia = (int)if_nametoindex("ra0");
    s = socket(AF_INET, SOCK_DGRAM, 0);
    r.ifr_flags = IFF_UP;
    CHECK(ioctl(s, SIOCSIFFLAGS, &r) == 0, "up");
    close(s);
    CHECK(addr(ia, "10.60.0.1", 24) == 0 && addr(ia, "fd60::1", 64) == 0, "addresses");

    CHECK(route((struct way){ .dst = "198.51.100.0", .plen = 24, .mtu = 1000 }) == 0, "198.51.100.0/24 mtu 1000");
    CHECK(route((struct way){ .dst = "203.0.113.0", .plen = 24, .advmss = 700, .hops = 33 }) == 0, "203.0.113.0/24 advmss 700 hoplimit 33");
    CHECK(route((struct way){ .dst = "2001:db8::", .plen = 32, .mtu = 1300 }) == 0, "2001:db8::/32 mtu 1300");
    CHECK(route((struct way){ .dst = "2001:db9::", .plen = 32, .advmss = 900, .hops = 44 }) == 0, "2001:db9::/32 advmss 900 hoplimit 44");
    is("the first listed", shown("198.51.100.0", 24), "1000 0 0");
    is("the second", shown("203.0.113.0", 24), "0 700 33");
    is("the IPv6 one", shown("2001:db8::", 32), "1300 0 0");
    is("route get", get("198.51.100.7"), "1000 0 0");

    s = udp("198.51.100.7", 0);
    CHECK(path(s, 0) == 1000, "IP_MTU 1000 (%d)", path(s, 0));
    CHECK(send(s, big, 1400, 0) == 1400, "1400 bytes that may be cut");
    while (sum < 1408 && (n = packet(17)))
        sum += n - 20, most = n > most ? n : most;
    CHECK(sum == 1408 && most <= 1000, "come in pieces of 1000 at most (%d in all, the largest %d)", sum, most);
    close(s);
    s = udp("198.51.100.7", 1);
    CHECK(send(s, big, 1400, 0) == -1 && errno == EMSGSIZE, "that may not: EMSGSIZE");
    CHECK(send(s, big, 972, 0) == 972 && packet(17) == 1000, "972 go whole");
    close(s);
    s = udp("10.60.0.9", 0);
    CHECK(path(s, 0) == 1500 && send(s, big, 1400, 0) == 1400 && packet(17) == 1428, "elsewhere: 1500");
    close(s);
    n = syn("198.51.100.7", &ttl);
    CHECK(n == 960 && ttl == 64, "a SYN offers 960 (%d), TTL 64 (%d)", n, ttl);
    n = syn("203.0.113.7", &ttl);
    CHECK(n == 700 && ttl == 33, "advmss: 700 (%d), hoplimit: 33 (%d)", n, ttl);

    s = udp("2001:db8::7", 0);
    CHECK(path(s, 1) == 1300, "IPV6_MTU 1300 (%d)", path(s, 1));
    CHECK(send(s, big, 1400, 0) == 1400 && (n = packet(44)) && n <= 1300, "IPv6: 1400 in pieces of 1300 at most (%d)", n);
    close(s);
    while (packet(44))
        ;
    n = syn("2001:db8::7", &ttl);
    CHECK(n == 1240 && ttl == 64, "a SYN offers 1240 (%d), hop limit 64 (%d)", n, ttl);
    n = syn("2001:db9::7", &ttl);
    CHECK(n == 900 && ttl == 44, "advmss: 900 (%d), hoplimit: 44 (%d)", n, ttl);
    s = udp("2001:db9::7", 0);
    n = 5;
    setsockopt(s, IPPROTO_IPV6, IPV6_UNICAST_HOPS, &n, sizeof n);
    CHECK(send(s, big, 10, 0) == 10 && packet(17) && p[7] == 5, "a socket's own goes first (%d)", p[7]);
    close(s);

    CHECK(hop_limit("all", 0) == 64 && hop_limit("default", 0) == 64 && hop_limit("lo", 0) == 64 && hop_limit("ra0", 0) == 64,
          "hop_limit: 64 everywhere");
    CHECK(hop_limit("ra0", 77) == 77 && hop_limit("ra0", 0) == 77, "ra0's 77");
    n = hops_to("2001:db8::7", &ttl);
    CHECK(n == 77 && ttl == 77, "packets go with it (%d), and IPV6_UNICAST_HOPS says so (%d)", n, ttl);
    n = hops_to("2001:db9::7", &ttl);
    CHECK(n == 44 && ttl == 44, "a route's goes first (%d, %d)", n, ttl);
    syn("2001:db8::7", &ttl);
    CHECK(ttl == 77, "TCP too (%d)", ttl);
    CHECK(hop_limit("ra0", 256) == -EINVAL && hop_limit("ra0", -1) == -EINVAL && hop_limit("ra0", 0) == 77, "256 and -1: EINVAL");
    CHECK(hop_limit("all", 50) == 50 && hop_limit("ra0", 0) == 77, "all's 50 leaves ra0's");
    s = socket(AF_INET6, SOCK_DGRAM, 0);
    socklen_t ol = sizeof ttl;
    getsockopt(s, IPPROTO_IPV6, IPV6_UNICAST_HOPS, &ttl, &ol);
    CHECK(ttl == 50, "a socket not connected: all's (%d)", ttl);
    close(s);
    CHECK(hop_limit("default", 99) == 99, "default 99");
    strcpy(r.ifr_name, "ra1");
    r.ifr_flags = IFF_TUN | IFF_NO_PI;
    int fb = open("/dev/net/tun", O_RDWR);
    CHECK(ioctl(fb, TUNSETIFF, &r) == 0 && hop_limit("ra1", 0) == 99 && hop_limit("ra0", 0) == 77, "a new interface's 99 (%d)", hop_limit("ra1", 0));
    close(fb);

    FILE *v = fopen("/proc/version", "r");
    char line[256] = "";
    if (v && fgets(line, sizeof line, v) && strcasestr(line, "rainyday")) {
        CHECK(route((struct way){ .dst = "192.0.2.0", .plen = 24, .multi = 1 }) == -EOPNOTSUPP, "two gateways: refused");
        CHECK(route((struct way){ .dst = "192.0.2.0", .plen = 24, .tos = 16 }) == -EOPNOTSUPP, "a TOS: refused");
        CHECK(route((struct way){ .dst = "192.0.2.0", .plen = 24, .other = 10 }) == -EOPNOTSUPP, "initcwnd: refused");
        is("and none made", shown("192.0.2.0", 24), "not there");
    }
    if (!bad)
        printf("routemtutest: ok\n");
    return bad;
}

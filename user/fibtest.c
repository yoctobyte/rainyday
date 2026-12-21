/* Rainyday: policy routing, as tailscaled sets it up. There are two TUNs,
   fa0 (10.60.0.1/24, "the LAN") and fb0 (10.61.0.1/24, "tailscale0").
   Table 52 holds 100.64.0.0/10 via fb0 and is looked up from rule 5270.
   A socket marked 0x80000 (SO_MARK) is sent to main by rule 5210, so it
   takes main's default route (fa0) instead. Rule 5000 looks up main with
   suppress_prefixlength 0: main's default does not count, but its subnets
   do. A "throw" route in table 52 hands the packet back to the rules.
   Rules are dumped (RTM_GETRULE) and deleted. Root. Prints
   "fibtest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fib_rules.h>
#include <linux/if_tun.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int bad, nl;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("fibtest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

static uint8_t req[512];
static size_t rlen;

static void *start(int type, int flags, size_t hdr)
{
    memset(req, 0, sizeof req);
    struct nlmsghdr *h = (void *)req;
    h->nlmsg_type = (uint16_t)type;
    h->nlmsg_flags = (uint16_t)(NLM_F_REQUEST | NLM_F_ACK | flags);
    rlen = NLMSG_LENGTH(hdr);
    return NLMSG_DATA(h);
}

static void a32(int type, uint32_t v)
{
    struct rtattr *a = (void *)(req + NLMSG_ALIGN(rlen));
    a->rta_type = (uint16_t)type;
    a->rta_len = RTA_LENGTH(4);
    memcpy(RTA_DATA(a), &v, 4);
    rlen = NLMSG_ALIGN(rlen) + RTA_ALIGN(a->rta_len);
}

static int send_req(void)       /* 0 or the error */
{
    ((struct nlmsghdr *)req)->nlmsg_len = (uint32_t)rlen;
    if (send(nl, req, rlen, 0) < 0)
        return -errno;
    uint8_t b[4096];
    ssize_t n = recv(nl, b, sizeof b, 0);
    struct nlmsghdr *h = (void *)b;
    if (n < (ssize_t)sizeof *h || h->nlmsg_type != NLMSG_ERROR)
        return -999;
    return ((struct nlmsgerr *)NLMSG_DATA(h))->error;
}

static int route(int type, uint32_t table, const char *dst, int plen, int oif, int rtype)
{
    struct rtmsg *r = start(type, type == RTM_NEWROUTE ? NLM_F_CREATE | NLM_F_REPLACE : 0, sizeof *r);
    r->rtm_family = AF_INET;
    r->rtm_dst_len = (uint8_t)plen;
    r->rtm_table = RT_TABLE_UNSPEC;
    r->rtm_type = (uint8_t)rtype;
    r->rtm_scope = rtype == RTN_UNICAST ? RT_SCOPE_LINK : RT_SCOPE_UNIVERSE;
    a32(RTA_TABLE, table);
    if (plen) {
        struct in_addr d;
        inet_aton(dst, &d);
        a32(RTA_DST, d.s_addr);
    }
    if (oif)
        a32(RTA_OIF, (uint32_t)oif);
    return send_req();
}

static int rule(int type, uint32_t prio, uint32_t table, uint32_t mark, uint32_t mask, int suppress)
{
    struct fib_rule_hdr *f = start(type, type == RTM_NEWRULE ? NLM_F_CREATE : 0, sizeof *f);
    f->family = AF_INET;
    f->action = FR_ACT_TO_TBL;
    a32(FRA_PRIORITY, prio);
    a32(FRA_TABLE, table);
    if (mask) {
        a32(FRA_FWMARK, mark);
        a32(FRA_FWMASK, mask);
    }
    if (suppress >= 0)
        a32(FRA_SUPPRESS_PREFIXLEN, (uint32_t)suppress);
    return send_req();
}

static void a128(int type, const struct in6_addr *v)
{
    struct rtattr *a = (void *)(req + NLMSG_ALIGN(rlen));
    a->rta_type = (uint16_t)type;
    a->rta_len = RTA_LENGTH(16);
    memcpy(RTA_DATA(a), v, 16);
    rlen = NLMSG_ALIGN(rlen) + RTA_ALIGN(a->rta_len);
}

/* IPv6's (0165): a route (dst 0: default), a rule, an address */
static int route6(int type, uint32_t table, const char *dst, int plen, int oif, int rtype)
{
    struct rtmsg *r = start(type, type == RTM_NEWROUTE ? NLM_F_CREATE | NLM_F_REPLACE : 0, sizeof *r);
    r->rtm_family = AF_INET6;
    r->rtm_dst_len = (uint8_t)plen;
    r->rtm_type = (uint8_t)rtype;
    a32(RTA_TABLE, table);
    if (plen) {
        struct in6_addr d;
        inet_pton(AF_INET6, dst, &d);
        a128(RTA_DST, &d);
    }
    if (oif)
        a32(RTA_OIF, (uint32_t)oif);
    return send_req();
}

static int rule6(int type, uint32_t prio, uint32_t table, uint32_t mark, uint32_t mask)
{
    struct fib_rule_hdr *f = start(type, type == RTM_NEWRULE ? NLM_F_CREATE : 0, sizeof *f);
    f->family = AF_INET6;
    f->action = FR_ACT_TO_TBL;
    a32(FRA_PRIORITY, prio);
    a32(FRA_TABLE, table);
    if (mask) {
        a32(FRA_FWMARK, mark);
        a32(FRA_FWMASK, mask);
    }
    return send_req();
}

static int addr6(int index, const char *a, int plen)
{
    struct ifaddrmsg *m = start(RTM_NEWADDR, NLM_F_CREATE, sizeof *m);
    m->ifa_family = AF_INET6;
    m->ifa_prefixlen = (uint8_t)plen;
    m->ifa_index = (uint32_t)index;
    struct in6_addr v;
    inet_pton(AF_INET6, a, &v);
    a128(IFA_LOCAL, &v);
    return send_req();
}

static int tun(const char *name, uint32_t addr)
{
    int fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, name);
    r.ifr_flags = IFF_TUN | IFF_NO_PI;
    if (fd < 0 || ioctl(fd, TUNSETIFF, &r) < 0)
        return -1;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in *a = (struct sockaddr_in *)&r.ifr_addr;
    a->sin_family = AF_INET;
    a->sin_addr.s_addr = htonl(addr);
    ioctl(s, SIOCSIFADDR, &r);
    a->sin_addr.s_addr = htonl(0xffffff00);
    ioctl(s, SIOCSIFNETMASK, &r);
    ioctl(s, SIOCGIFFLAGS, &r);
    r.ifr_flags |= IFF_UP;
    ioctl(s, SIOCSIFFLAGS, &r);
    close(s);
    return fd;
}

static int fa, fb;

/* where a datagram to dst goes: 'a', 'b', or the send's error */
static int where(const char *dst, uint32_t mark)
{
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    if (mark)
        setsockopt(u, SOL_SOCKET, SO_MARK, &mark, sizeof mark);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(9) };
    inet_aton(dst, &to.sin_addr);
    uint8_t p[2048];
    while (read(fa, p, sizeof p) > 0 || read(fb, p, sizeof p) > 0)
        ;
    int r = sendto(u, "x", 1, 0, (void *)&to, sizeof to) == 1 ? 0 : errno;
    close(u);
    if (r)
        return r;
    struct pollfd pf[2] = { { fa, POLLIN, 0 }, { fb, POLLIN, 0 } };
    if (poll(pf, 2, 500) <= 0)
        return -1;
    return pf[0].revents & POLLIN ? 'a' : 'b';
}

/* where an IPv6 datagram to dst goes: 'a', 'b', or the send's error */
static int where6(const char *dst, uint32_t mark)
{
    int u = socket(AF_INET6, SOCK_DGRAM, 0);
    if (mark)
        setsockopt(u, SOL_SOCKET, SO_MARK, &mark, sizeof mark);
    struct sockaddr_in6 to = { .sin6_family = AF_INET6, .sin6_port = htons(9) };
    inet_pton(AF_INET6, dst, &to.sin6_addr);
    uint8_t p[2048];
    while (read(fa, p, sizeof p) > 0 || read(fb, p, sizeof p) > 0)
        ;
    int r = sendto(u, "x", 1, 0, (void *)&to, sizeof to) == 1 ? 0 : errno;
    close(u);
    if (r)
        return r;
    struct pollfd pf[2] = { { fa, POLLIN, 0 }, { fb, POLLIN, 0 } };
    if (poll(pf, 2, 500) <= 0)
        return -1;
    return pf[0].revents & POLLIN ? 'a' : 'b';
}

int main(void)
{
    nl = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    fa = tun("fa0", 0x0a3c0001);
    fb = tun("fb0", 0x0a3d0001);
    CHECK(nl >= 0 && fa >= 0 && fb >= 0, "netlink and two TUNs");
    int ia = (int)if_nametoindex("fa0"), ib = (int)if_nametoindex("fb0");

    int w0 = where("100.100.1.1", 0);   /* (out of eth0 by its DHCP default route, if the VM has a NIC) */
    CHECK(w0 == ENETUNREACH || w0 == -1, "neither TUN at first (%d)", w0);
    CHECK(route(RTM_NEWROUTE, 254, 0, 0, ia, RTN_UNICAST) == 0, "main: default dev fa0");
    CHECK(where("100.100.1.1", 0) == 'a', "by main's default");
    CHECK(route(RTM_NEWROUTE, 52, "100.64.0.0", 10, ib, RTN_UNICAST) == 0, "table 52: 100.64/10 dev fb0");
    CHECK(where("100.100.1.1", 0) == 'a', "table 52 unused without a rule");
    CHECK(rule(RTM_NEWRULE, 5270, 52, 0, 0, -1) == 0, "rule 5270 lookup 52");
    CHECK(where("100.100.1.1", 0) == 'b', "rule 5270 before main: by table 52");
    CHECK(where("10.60.0.7", 0) == 'a', "outside table 52: main's subnet");

    /* tailscaled's own traffic, marked: main */
    CHECK(rule(RTM_NEWRULE, 5210, 254, 0x80000, 0xff0000, -1) == 0, "rule 5210 fwmark 0x80000/0xff0000 lookup main");
    CHECK(where("100.100.1.1", 0x80000) == 'a', "a marked socket by main");
    CHECK(where("100.100.1.1", 0x10000) == 'b', "another mark by table 52");

    /* lookup main suppress_prefixlength 0: main's subnets, not its default */
    CHECK(rule(RTM_NEWRULE, 5000, 254, 0, 0, 0) == 0, "rule 5000 lookup main suppress_prefixlength 0");
    CHECK(where("100.100.1.1", 0) == 'b', "main's default suppressed");
    CHECK(where("10.60.0.7", 0) == 'a', "main's subnet not");

    /* a throw route in 52: back to the rules (main's default) */
    CHECK(route(RTM_NEWROUTE, 52, "100.100.0.0", 16, 0, RTN_THROW) == 0, "throw 100.100/16 in 52");
    CHECK(where("100.100.1.1", 0) == 'a', "thrown on to main");
    CHECK(where("100.101.1.1", 0) == 'b', "the rest of 52 still");
    CHECK(route(RTM_DELROUTE, 52, "100.100.0.0", 16, 0, RTN_THROW) == 0, "throw deleted");

    /* the rules dumped */
    struct fib_rule_hdr *f = start(RTM_GETRULE, NLM_F_DUMP, sizeof *f);
    f->family = AF_INET;
    ((struct nlmsghdr *)req)->nlmsg_len = (uint32_t)rlen;
    send(nl, req, rlen, 0);
    int seen5270 = 0, rules = 0, done = 0;
    while (!done) {
        uint8_t b[8192];
        ssize_t n = recv(nl, b, sizeof b, 0);
        if (n <= 0)
            break;
        for (struct nlmsghdr *h = (void *)b; NLMSG_OK(h, (size_t)n); h = NLMSG_NEXT(h, n)) {
            if (h->nlmsg_type == NLMSG_DONE || h->nlmsg_type == NLMSG_ERROR) {
                done = 1;
                break;
            }
            rules++;
            struct rtattr *a = (void *)((uint8_t *)NLMSG_DATA(h) + NLMSG_ALIGN(sizeof *f));
            int len = (int)h->nlmsg_len - NLMSG_LENGTH(sizeof *f);
            for (; RTA_OK(a, len); a = RTA_NEXT(a, len))
                if (a->rta_type == FRA_PRIORITY && *(uint32_t *)RTA_DATA(a) == 5270)
                    seen5270 = 1;
        }
    }
    CHECK(rules == 6 && seen5270, "6 rules dumped, 5270 among them (%d)", rules);

    CHECK(rule(RTM_DELRULE, 5270, 52, 0, 0, -1) == 0, "rule 5270 deleted");
    CHECK(rule(RTM_DELRULE, 5270, 52, 0, 0, -1) == -ENOENT, "not twice");
    CHECK(where("100.100.1.1", 0) == 'a', "table 52 unused again: main's default");
    /* IPv6: the same setup (0165) */
    CHECK(addr6(ia, "2001:db8:a::1", 64) == 0, "fa0: 2001:db8:a::1/64");
    CHECK(route6(RTM_NEWROUTE, 254, 0, 0, ia, RTN_UNICAST) == 0, "IPv6 main: default dev fa0");
    CHECK(where6("2001:db8:ff::1", 0) == 'a', "IPv6 by main's default");
    CHECK(route6(RTM_NEWROUTE, 52, 0, 0, ib, RTN_UNICAST) == 0, "IPv6 table 52: default dev fb0");
    CHECK(where6("2001:db8:ff::1", 0) == 'a', "IPv6 table 52 unused without a rule");
    CHECK(rule6(RTM_NEWRULE, 5270, 52, 0, 0) == 0, "IPv6 rule 5270: lookup 52");
    CHECK(where6("2001:db8:ff::1", 0) == 'b', "IPv6 by table 52");
    CHECK(rule6(RTM_NEWRULE, 5210, 254, 0x80000, 0xff0000) == 0, "IPv6 rule 5210: the mark to main");
    CHECK(where6("2001:db8:ff::1", 0x80000) == 'a', "IPv6 marked: main");
    CHECK(where6("2001:db8:a::9", 0) == 'b', "IPv6 table 52 before main's subnet too");
    {
        struct fib_rule_hdr *f6 = start(RTM_GETRULE, NLM_F_DUMP, sizeof *f6);
        f6->family = AF_INET6;
        ((struct nlmsghdr *)req)->nlmsg_len = (uint32_t)rlen;
        send(nl, req, rlen, 0);
        int n6 = 0, fin = 0;
        while (!fin) {
            uint8_t b[8192];
            ssize_t n = recv(nl, b, sizeof b, 0);
            if (n <= 0)
                break;
            for (struct nlmsghdr *h = (void *)b; NLMSG_OK(h, (size_t)n); h = NLMSG_NEXT(h, n)) {
                if (h->nlmsg_type == NLMSG_DONE || h->nlmsg_type == NLMSG_ERROR) {
                    fin = 1;
                    break;
                }
                n6 += ((struct fib_rule_hdr *)NLMSG_DATA(h))->family == AF_INET6;
            }
        }
        CHECK(n6 == 4, "4 IPv6 rules dumped (%d)", n6);
    }
    CHECK(rule6(RTM_DELRULE, 5270, 52, 0, 0) == 0 && rule6(RTM_DELRULE, 5210, 254, 0x80000, 0xff0000) == 0,
          "IPv6 rules deleted");
    CHECK(where6("2001:db8:ff::1", 0) == 'a', "IPv6 main again");
    {   /* path MTU: a 1400-byte datagram out of fa0, a Packet Too Big (1280) back: the next one EMSGSIZE */
        int u6 = socket(AF_INET6, SOCK_DGRAM, 0);
        struct sockaddr_in6 to = { .sin6_family = AF_INET6, .sin6_port = htons(9) };
        inet_pton(AF_INET6, "2001:db8:ff::7", &to.sin6_addr);
        static uint8_t big[1400], pk[2048];
        uint8_t q;
        while (read(fa, &q, 1) > 0)
            ;
        CHECK(sendto(u6, big, sizeof big, 0, (void *)&to, sizeof to) == (ssize_t)sizeof big, "1400 bytes to 2001:db8:ff::7");
        struct pollfd pf = { fa, POLLIN, 0 };
        ssize_t n = poll(&pf, 1, 500) == 1 ? read(fa, pk, sizeof pk) : -1;
        CHECK(n == 40 + 8 + 1400, "it went out of fa0 (%zd)", n);
        if (n > 0) {
            static uint8_t m[1280];
            size_t q6 = 1280 - 40 - 8;
            memset(m, 0, 48);
            m[0] = 0x60;
            m[4] = (uint8_t)((8 + q6) >> 8), m[5] = (uint8_t)(8 + q6);
            m[6] = 58, m[7] = 64;
            inet_pton(AF_INET6, "2001:db8:ff::99", m + 8);  /* a router on the way */
            memcpy(m + 24, pk + 8, 16);                     /* to our address */
            m[40] = 2;                                      /* packet too big */
            m[44] = 0, m[45] = 0, m[46] = 0x05, m[47] = 0x00;       /* MTU 1280 */
            memcpy(m + 48, pk, q6);
            uint32_t sum = 0;
            for (int i = 8; i < 40; i += 2)
                sum += (uint32_t)(m[i] << 8 | m[i + 1]);
            sum += (uint32_t)(8 + q6) + 58;
            for (size_t i = 40; i < 40 + 8 + q6; i += 2)
                sum += (uint32_t)(m[i] << 8 | m[i + 1]);
            while (sum >> 16)
                sum = (sum & 0xFFFF) + (sum >> 16);
            m[42] = (uint8_t)(~sum >> 8), m[43] = (uint8_t)~sum;
            CHECK(write(fa, m, 40 + 8 + q6) == (ssize_t)(40 + 8 + q6), "a Packet Too Big written");
            errno = 0;
            CHECK(sendto(u6, big, sizeof big, 0, (void *)&to, sizeof to) == -1 && errno == EMSGSIZE,
                  "then 1400 bytes: EMSGSIZE");
            CHECK(sendto(u6, big, 1200, 0, (void *)&to, sizeof to) == 1200, "1200 still go");
        }
        close(u6);
    }

    close(fb);
    CHECK(route(RTM_DELROUTE, 52, "100.64.0.0", 10, 0, RTN_UNICAST) == -ESRCH, "fb0's route gone with it");
    CHECK(route6(RTM_DELROUTE, 52, 0, 0, 0, RTN_UNICAST) == -ESRCH, "fb0's IPv6 route gone with it");
    int m = 0x80000;
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    socklen_t ml = sizeof m;
    CHECK(setsockopt(u, SOL_SOCKET, SO_MARK, &m, sizeof m) == 0 && (m = 0, getsockopt(u, SOL_SOCKET, SO_MARK, &m, &ml)) == 0 &&
          m == 0x80000, "SO_MARK read back");

    if (!bad)
        printf("fibtest: ok\n");
    return bad;
}

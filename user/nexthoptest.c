/* Rainyday: nexthop objects (net/nexthop.c), as systemd-networkd uses them,
   and what rtnetlink's listeners are told of IPv6. Two TUNs, ra0 and rb0:
   routes by a nexthop's number go where it says; follow it when it is
   replaced; go when it is deleted or its interface goes down; what is
   refused. IPv6 addresses told when added, usable (after duplicate address
   detection), run out and deleted; a route's src and lifetime. Root.
   "nexthoptest: ok". The same on Linux. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_addr.h>
#include <linux/if_tun.h>
#include <linux/netlink.h>
#include <linux/nexthop.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad, nl, ev, fa, fb, ia, ib;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("nexthoptest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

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

static int tapix;               /* the one whose addresses are looked for first (DAD) */

static int addr(int type, int ix, const char *a, int plen, uint32_t valid)
{
    struct ifaddrmsg *m = start(type, NLM_F_CREATE, sizeof *m);
    m->ifa_family = (uint8_t)fam(a);
    m->ifa_prefixlen = (uint8_t)plen;
    m->ifa_index = (uint32_t)ix;
    put_ip(IFA_LOCAL, a);
    if (fam(a) == AF_INET6 && ix != tapix)
        a32(IFA_FLAGS, IFA_F_NODAD);
    if (valid) {
        uint32_t ci[4] = { valid, valid, 0, 0 };
        put(IFA_CACHEINFO, ci, sizeof ci);
    }
    return go();
}

struct nh { uint32_t id; int family, oif; const char *gw; int blackhole; };

static int nh(int nlf, struct nh k)
{
    struct nhmsg *m = start(RTM_NEWNEXTHOP, nlf, sizeof *m);
    m->nh_family = (uint8_t)(k.family ? k.family : AF_INET);
    m->nh_protocol = RTPROT_STATIC;
    if (k.id)
        a32(NHA_ID, k.id);
    if (k.blackhole)
        put(NHA_BLACKHOLE, "", 0);
    if (k.oif)
        a32(NHA_OIF, (uint32_t)k.oif);
    if (k.gw)
        put_ip(NHA_GATEWAY, k.gw);
    return go();
}
#define EXCL (NLM_F_CREATE | NLM_F_EXCL)
#define REPL (NLM_F_CREATE | NLM_F_REPLACE)

static int nh_del(uint32_t id)
{
    start(RTM_DELNEXTHOP, 0, sizeof(struct nhmsg));
    a32(NHA_ID, id);
    return go();
}

static int route(int type, const char *dst, int plen, uint32_t id, int oif, const char *src, uint32_t expires)
{
    struct rtmsg *r = start(type, NLM_F_CREATE, sizeof *r);
    r->rtm_family = (uint8_t)fam(dst);
    r->rtm_dst_len = (uint8_t)plen;
    r->rtm_table = RT_TABLE_MAIN;
    r->rtm_type = RTN_UNICAST;
    if (type == RTM_NEWROUTE)
        r->rtm_protocol = RTPROT_STATIC;
    if (plen)
        put_ip(RTA_DST, dst);
    if (id)
        a32(RTA_NH_ID, id);
    if (oif)
        a32(RTA_OIF, (uint32_t)oif);
    if (src)
        put_ip(RTA_PREFSRC, src);
    if (expires)
        a32(RTA_EXPIRES, expires);
    return go();
}

static char list[4096];
/* "[-]what " for each message about nexthops ("nhID/gw/oif", oif as a or b),
   IPv6 addresses ("addr", ? while tentative) and routes with a nexthop */
static void one(struct nlmsghdr *h)
{
    char t[200] = "", gw[64] = "-", a6[64] = "";
    uint32_t id = 0, oif = 0, fl = 0;
    int bh = 0, l;
    if (h->nlmsg_type == RTM_NEWNEXTHOP || h->nlmsg_type == RTM_DELNEXTHOP) {
        struct nhmsg *m = NLMSG_DATA(h);
        l = (int)h->nlmsg_len - (int)NLMSG_LENGTH(sizeof *m);
        for (struct rtattr *a = (void *)((uint8_t *)m + NLMSG_ALIGN(sizeof *m)); RTA_OK(a, l); a = RTA_NEXT(a, l)) {
            if (a->rta_type == NHA_ID) memcpy(&id, RTA_DATA(a), 4);
            if (a->rta_type == NHA_OIF) memcpy(&oif, RTA_DATA(a), 4);
            if (a->rta_type == NHA_BLACKHOLE) bh = 1;
            if (a->rta_type == NHA_GATEWAY) inet_ntop(m->nh_family, RTA_DATA(a), gw, sizeof gw);
        }
        snprintf(t, sizeof t, "%snh%u/%s/%s ", h->nlmsg_type == RTM_DELNEXTHOP ? "-" : "", id, bh ? "blackhole" : gw,
                 (int)oif == ia ? "a" : (int)oif == ib ? "b" : "-");
    } else if (h->nlmsg_type == RTM_NEWADDR || h->nlmsg_type == RTM_DELADDR) {
        struct ifaddrmsg *m = NLMSG_DATA(h);
        l = (int)IFA_PAYLOAD(h);
        fl = m->ifa_flags;
        for (struct rtattr *a = IFA_RTA(m); RTA_OK(a, l); a = RTA_NEXT(a, l)) {
            if (a->rta_type == IFA_ADDRESS && m->ifa_family == AF_INET6) inet_ntop(AF_INET6, RTA_DATA(a), a6, sizeof a6);
            if (a->rta_type == IFA_FLAGS) memcpy(&fl, RTA_DATA(a), 4);
        }
        if (a6[0] && strncmp(a6, "fe80", 4) && strcmp(a6, "::1"))
            snprintf(t, sizeof t, "%s%s/%d%s ", h->nlmsg_type == RTM_DELADDR ? "-" : "", a6, m->ifa_prefixlen, fl & IFA_F_TENTATIVE ? "?" : "");
    }
    strncat(list, t, sizeof list - strlen(list) - 1);
}

static const char *heard(void)
{
    static uint8_t b[32768];
    ssize_t n;
    list[0] = 0;
    while ((n = recv(ev, b, sizeof b, MSG_DONTWAIT)) > 0)
        for (struct nlmsghdr *h = (void *)b; NLMSG_OK(h, (size_t)n); h = NLMSG_NEXT(h, n))
            one(h);
    return list;
}

static const char *dump(int oif)
{
    start(RTM_GETNEXTHOP, NLM_F_DUMP, sizeof(struct nhmsg));
    if (oif)
        a32(NHA_OIF, (uint32_t)oif);
    ((struct nlmsghdr *)req)->nlmsg_len = (uint32_t)rlen;
    send(nl, req, rlen, 0);
    list[0] = 0;
    for (;;) {
        static uint8_t b[32768];
        ssize_t n = recv(nl, b, sizeof b, 0);
        if (n <= 0)
            return list;
        for (struct nlmsghdr *h = (void *)b; NLMSG_OK(h, (size_t)n); h = NLMSG_NEXT(h, n)) {
            if (h->nlmsg_type == NLMSG_DONE || h->nlmsg_type == NLMSG_ERROR)
                return list;
            one(h);
        }
    }
}

static void is(const char *what, const char *got, const char *want)
{
    if (strcmp(got, want) == 0)
        return;
    printf("nexthoptest: FAIL %s: \"%s\", wanted \"%s\"\n", what, got, want);
    bad = 1;
}

static int tun(const char *name, int *ix, int kind)
{
    int fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK), s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, name);
    r.ifr_flags = (short)(kind | IFF_NO_PI);
    if (fd < 0 || ioctl(fd, TUNSETIFF, &r) < 0)
        return -1;
    ioctl(s, SIOCGIFFLAGS, &r);
    r.ifr_flags |= IFF_UP;
    ioctl(s, SIOCSIFFLAGS, &r);
    close(s);
    *ix = (int)if_nametoindex(name);
    return fd;
}

/* which TUN the next packet of proto to dst comes out of: 'a', 'b'; 0 none.
   (IPv6's own multicast chatter passed over) */
static char out(const char *dst)
{
    uint8_t want[16], p[2048];
    int six = inet_pton(fam(dst), dst, want) && fam(dst) == AF_INET6;
    for (;;) {
        struct pollfd pf[2] = { { fa, POLLIN, 0 }, { fb, POLLIN, 0 } };
        if (poll(pf, 2, 400) <= 0)
            return 0;
        for (int i = 0; i < 2; i++)
            if ((pf[i].revents & POLLIN) && read(pf[i].fd, p, sizeof p) > 0 && (p[0] >> 4) == (six ? 6 : 4) &&
                memcmp(p + (six ? 24 : 16), want, six ? 16 : 4) == 0)
                return i ? 'b' : 'a';
    }
}

static socklen_t sa(struct sockaddr_storage *s, const char *a, int port)
{
    memset(s, 0, sizeof *s);
    s->ss_family = (sa_family_t)fam(a);
    if (fam(a) == AF_INET6) {
        struct sockaddr_in6 *x = (void *)s;
        x->sin6_port = htons((uint16_t)port);
        inet_pton(AF_INET6, a, &x->sin6_addr);
        return sizeof *x;
    }
    struct sockaddr_in *x = (void *)s;
    x->sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, a, &x->sin_addr);
    return sizeof *x;
}

static char where(const char *dst)
{
    uint8_t p[2048];
    while (read(fa, p, sizeof p) > 0 || read(fb, p, sizeof p) > 0)
        ;
    int s = socket(fam(dst), SOCK_DGRAM, 0);
    struct sockaddr_storage a;
    socklen_t l = sa(&a, dst, 9);
    int r = sendto(s, "x", 1, 0, (void *)&a, l) == 1;
    close(s);
    return r ? out(dst) : '!';
}

static const char *from(const char *dst)
{
    static char t[64];
    int s = socket(fam(dst), SOCK_DGRAM, 0);
    struct sockaddr_storage a;
    socklen_t l = sa(&a, dst, 9);
    t[0] = 0;
    if (connect(s, (void *)&a, l) == 0 && (l = sizeof a) && getsockname(s, (void *)&a, &l) == 0)
        inet_ntop(a.ss_family, a.ss_family == AF_INET6 ? (void *)&((struct sockaddr_in6 *)&a)->sin6_addr :
                                                         (void *)&((struct sockaddr_in *)&a)->sin_addr, t, sizeof t);
    close(s);
    return t;
}

static void up(const char *name, int on)
{
    struct ifreq r;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, name);
    ioctl(s, SIOCGIFFLAGS, &r);
    r.ifr_flags = (short)(on ? r.ifr_flags | IFF_UP : r.ifr_flags & ~IFF_UP);
    ioctl(s, SIOCSIFFLAGS, &r);
    close(s);
}

int main(void)
{
    if (unshare(CLONE_NEWNET))
        CHECK(0, "a network namespace");
    nl = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    ev = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    struct sockaddr_nl g = { .nl_family = AF_NETLINK, .nl_groups = RTMGRP_IPV6_IFADDR | 1u << (RTNLGRP_NEXTHOP - 1) };
    CHECK(bind(ev, (void *)&g, sizeof g) == 0, "a listener");
    fa = tun("ra0", &ia, IFF_TUN);
    fb = tun("rb0", &ib, IFF_TUN);
    CHECK(fa >= 0 && fb >= 0, "two TUNs");
    up("lo", 1);
    CHECK(addr(RTM_NEWADDR, ia, "10.60.0.1", 24, 0) == 0 && addr(RTM_NEWADDR, ib, "10.61.0.1", 24, 0) == 0 &&
          addr(RTM_NEWADDR, ia, "fd60::1", 64, 0) == 0 && addr(RTM_NEWADDR, ib, "fd61::1", 64, 0) == 0, "addresses");
    is("IPv6 addresses told", heard(), "fd60::1/64 fd61::1/64 ");

    is("none", dump(0), "");
    CHECK(nh(EXCL, (struct nh){ .id = 10, .oif = ia, .gw = "10.60.0.9" }) == 0, "10 via 10.60.0.9 dev ra0");
    CHECK(nh(EXCL, (struct nh){ .id = 5, .family = AF_INET6, .oif = ib, .gw = "fd61::9" }) == 0, "5 via fd61::9 dev rb0");
    CHECK(nh(EXCL, (struct nh){ .id = 7, .oif = ib }) == 0, "7 dev rb0");
    CHECK(nh(EXCL, (struct nh){ .id = 8, .blackhole = 1 }) == 0, "8 blackhole");
    is("told", heard(), "nh10/10.60.0.9/a nh5/fd61::9/b nh7/-/b nh8/blackhole/- ");
    is("all, by number", dump(0), "nh5/fd61::9/b nh7/-/b nh8/blackhole/- nh10/10.60.0.9/a ");
    is("ra0's", dump(ia), "nh10/10.60.0.9/a ");
    CHECK(nh(EXCL, (struct nh){ .id = 10, .oif = ia }) == -EEXIST, "10 again: EEXIST");
    CHECK(nh(NLM_F_REPLACE, (struct nh){ .id = 11, .oif = ia }) == -ENOENT, "11 replaced: ENOENT");
    CHECK(nh(EXCL, (struct nh){ .id = 11 }) == -EINVAL, "no interface: EINVAL");
    CHECK(nh(EXCL, (struct nh){ .id = 11, .oif = 999 }) == -EINVAL, "no such interface: EINVAL");
    CHECK(nh(EXCL, (struct nh){ .id = 11, .oif = ia, .gw = "10.77.0.1" }) != 0, "a gateway not on its link");
    CHECK(nh(EXCL, (struct nh){ .id = 11, .oif = ia, .blackhole = 1 }) == -EINVAL, "a blackhole with an interface: EINVAL");
    CHECK(nh_del(99) == -ENOENT && nh_del(0) == -EINVAL, "deleting none");

    CHECK(route(RTM_NEWROUTE, "0.0.0.0", 0, 10, 0, 0, 0) == 0 && route(RTM_NEWROUTE, "2001:db8::", 32, 5, 0, 0, 0) == 0, "routes by them");
    CHECK(route(RTM_NEWROUTE, "198.51.100.0", 24, 99, 0, 0, 0) == -EINVAL, "by one that is not there: EINVAL");
    CHECK(route(RTM_NEWROUTE, "198.51.100.0", 24, 10, ia, 0, 0) == -EINVAL, "by one and an interface: EINVAL");
    CHECK(route(RTM_NEWROUTE, "2001:db9::", 32, 10, 0, 0, 0) == -EINVAL, "IPv6 by an IPv4 one: EINVAL");
    CHECK(where("192.0.2.1") == 'a' && where("2001:db8::7") == 'b', "they go there");
    is("from its interface's address", from("192.0.2.1"), "10.60.0.1");
    heard();
    CHECK(nh(REPL, (struct nh){ .id = 10, .oif = ib, .gw = "10.61.0.9" }) == 0 && where("192.0.2.1") == 'b', "replaced: its route follows");
    is("told of it", heard(), "nh10/10.61.0.9/b ");
    CHECK(route(RTM_NEWROUTE, "198.51.100.0", 24, 8, 0, 0, 0) == 0 && where("198.51.100.1") == '!' && where("192.0.2.1") == 'b', "a blackhole's");
    CHECK(route(RTM_DELROUTE, "198.51.100.0", 24, 7, 0, 0, 0) == -ESRCH && route(RTM_DELROUTE, "198.51.100.0", 24, 8, 0, 0, 0) == 0,
          "a route deleted by its own nexthop only");
    CHECK(nh_del(10) == 0 && where("192.0.2.1") == '!', "deleted: its route goes");
    is("told", heard(), "-nh10/10.61.0.9/b ");
    up("rb0", 0);
    is("rb0 down: its nexthops go", dump(0), "nh8/blackhole/- ");
    CHECK(nh(EXCL, (struct nh){ .id = 12, .oif = ib }) == -ENETDOWN, "on it while down: ENETDOWN");
    up("rb0", 1);
    CHECK(where("2001:db8::7") == '!', "and the route by one");
    heard();
    CHECK(nh(EXCL, (struct nh){ .oif = ib }) == 0, "a number chosen");
    CHECK(strncmp(heard(), "nh", 2) == 0 && strncmp(list, "nh0", 3), "told which (%s)", list);

    /* IPv6: a route's source and its end */
    CHECK(addr(RTM_NEWADDR, ia, "fd60::2", 64, 0) == 0 && route(RTM_NEWROUTE, "2001:db8::", 32, 0, ia, "fd60::1", 0) == 0 &&
          route(RTM_NEWROUTE, "2001:db9::", 32, 0, ia, "fd60::2", 0) == 0, "routes with a source");
    is("src fd60::1", from("2001:db8::7"), "fd60::1");
    is("src fd60::2", from("2001:db9::7"), "fd60::2");
    CHECK(route(RTM_NEWROUTE, "2001:dba::", 32, 0, ia, "fd60::77", 0) == -EINVAL, "a source not ours: EINVAL");
    CHECK(route(RTM_NEWROUTE, "2001:dbb::", 32, 0, ia, 0, 1) == 0 && where("2001:dbb::1") == 'a', "a route for a second");
    /* its address, told as it goes along: tentative, usable, run out, deleted */
    int it, ft = tun("rt0", &it, IFF_TAP);
    CHECK(ft >= 0, "a TAP");
    tapix = it;
    usleep(300000);
    heard();
    CHECK(addr(RTM_NEWADDR, it, "fd62::1", 64, 0) == 0, "an address on it");
    is("tentative", heard(), "fd62::1/64? ");
    char all[4096] = "";
    for (int i = 0; i < 50 && !strstr(all, "fd62::1/64 "); i++) {
        usleep(100000);
        strncat(all, heard(), sizeof all - strlen(all) - 1);
    }
    is("then usable", all, "fd62::1/64 ");
    CHECK(addr(RTM_NEWADDR, ia, "fd63::1", 64, 1) == 0, "an address for a second");
    usleep(200000);                     /* (Linux tells a moment later) */
    is("told", heard(), "fd63::1/64 ");
    all[0] = 0;
    for (int i = 0; i < 80 && !all[0]; i++) {
        usleep(100000);
        strncat(all, heard(), sizeof all - strlen(all) - 1);
    }
    is("run out", all, "-fd63::1/64 ");
    CHECK(addr(RTM_DELADDR, it, "fd62::1", 64, 0) == 0, "deleted");
    is("told so", heard(), "-fd62::1/64 ");
    for (int i = 0; i < 400 && where("2001:dbb::1") == 'a'; i++)
        usleep(100000);
    CHECK(where("2001:dbb::1") == '!', "the route for a second has gone");
    if (!bad)
        printf("nexthoptest: ok\n");
    return bad;
}

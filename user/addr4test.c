/* Rainyday: an interface's IPv4 addresses (ticket 0210). A TAP, ap0, whose
   other end this test is: several addresses, on one subnet (secondary) and
   on others; the source each destination is sent from; ARP answered for
   each; a primary's end with and without promote_secondaries; a peer
   address; lifetimes that run out; replace and EEXIST; noprefixroute, and a
   subnet's route deleted; a route's src; labels (ifconfig ap0:1) and the
   ioctls; what rtnetlink's listeners are told; policy rules with a selector
   not known, refused. Prints "addr4test: ok".

   On Linux, to compare: unshare -Urn addr4test */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fib_rules.h>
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
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int bad, nl, ev, tap, ix;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("addr4test: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

static uint8_t req[512];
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
static void aip(int type, const char *ip) { a32(type, inet_addr(ip)); }

static int go(void)             /* 0 or the error */
{
    struct nlmsghdr *h = (void *)req;
    h->nlmsg_len = (uint32_t)rlen;
    h->nlmsg_flags |= NLM_F_ACK;
    if (send(nl, req, rlen, 0) < 0)
        return -errno;
    uint8_t b[4096];
    ssize_t n = recv(nl, b, sizeof b, 0);
    h = (void *)b;
    if (n < (ssize_t)sizeof *h || h->nlmsg_type != NLMSG_ERROR)
        return -999;
    return ((struct nlmsgerr *)NLMSG_DATA(h))->error;
}

struct opt { const char *peer, *label; uint32_t valid, pref, flags, metric; };
#define EXCL (NLM_F_CREATE | NLM_F_EXCL)
#define REPL (NLM_F_CREATE | NLM_F_REPLACE)

static int addr(int type, int nlf, int index, const char *ip, int plen, const struct opt *o)
{
    struct ifaddrmsg *m = start(type, nlf, sizeof *m);
    m->ifa_family = AF_INET;
    m->ifa_prefixlen = (uint8_t)plen;
    m->ifa_index = (uint32_t)index;
    aip(IFA_LOCAL, ip);
    aip(IFA_ADDRESS, o && o->peer ? o->peer : ip);
    if (o && o->label)
        put(IFA_LABEL, o->label, strlen(o->label) + 1);
    if (o && o->flags)
        a32(IFA_FLAGS, o->flags);
    if (o && o->metric)
        a32(IFA_RT_PRIORITY, o->metric);
    if (o && o->valid) {
        uint32_t ci[4] = { o->pref, o->valid, 0, 0 };
        put(IFA_CACHEINFO, ci, sizeof ci);
    }
    return go();
}
#define ADD(ip, plen, o) addr(RTM_NEWADDR, EXCL, ix, ip, plen, o)
#define DEL(ip, plen) addr(RTM_DELADDR, 0, ix, ip, plen, 0)

static uint8_t delproto;        /* the protocol a route to delete must have; 0: any */

static int route(int type, int nlf, const char *dst, int plen, const char *gw, const char *src, int oif)
{
    struct rtmsg *r = start(type, nlf, sizeof *r);
    r->rtm_family = AF_INET;
    r->rtm_dst_len = (uint8_t)plen;
    r->rtm_table = RT_TABLE_MAIN;
    r->rtm_type = RTN_UNICAST;
    r->rtm_protocol = type == RTM_DELROUTE ? delproto : RTPROT_STATIC;
    r->rtm_scope = type == RTM_DELROUTE ? RT_SCOPE_NOWHERE : gw ? RT_SCOPE_UNIVERSE : RT_SCOPE_LINK;
    if (plen)
        aip(RTA_DST, dst);
    if (gw)
        aip(RTA_GATEWAY, gw);
    if (src)
        aip(RTA_PREFSRC, src);
    if (oif)
        a32(RTA_OIF, (uint32_t)oif);
    return go();
}

/* the interface's addresses, "ip/plen[s] ..." (s: secondary) with >peer,
   =label where they are not the usual; or the routes "dst/plen<src ..." */
static char list[2048];
static uint32_t life[2];        /* the last address's preferred and valid */

static const char *one(struct nlmsghdr *h, char *out, size_t max)
{
    out[0] = 0;
    char ip[16] = "", peer[16] = "", label[32] = "", src[16] = "";
    if (h->nlmsg_type == RTM_NEWADDR || h->nlmsg_type == RTM_DELADDR) {
        struct ifaddrmsg *m = NLMSG_DATA(h);
        if ((int)m->ifa_index != ix)
            return out;
        uint32_t fl = m->ifa_flags;
        size_t l = IFA_PAYLOAD(h);
        for (struct rtattr *a = IFA_RTA(m); RTA_OK(a, l); a = RTA_NEXT(a, l)) {
            if (a->rta_type == IFA_LOCAL)
                inet_ntop(AF_INET, RTA_DATA(a), ip, sizeof ip);
            if (a->rta_type == IFA_ADDRESS)
                inet_ntop(AF_INET, RTA_DATA(a), peer, sizeof peer);
            if (a->rta_type == IFA_LABEL)
                snprintf(label, sizeof label, "%s", (char *)RTA_DATA(a));
            if (a->rta_type == IFA_FLAGS)
                memcpy(&fl, RTA_DATA(a), 4);
            if (a->rta_type == IFA_CACHEINFO)
                memcpy(life, RTA_DATA(a), 8);
        }
        snprintf(out, max, "%s%s/%d%s%s%s%s%s ", h->nlmsg_type == RTM_DELADDR ? "-" : "", ip, m->ifa_prefixlen,
                 fl & IFA_F_SECONDARY ? "s" : "", strcmp(ip, peer) ? ">" : "", strcmp(ip, peer) ? peer : "",
                 strcmp(label, "ap0") ? "=" : "", strcmp(label, "ap0") ? label : "");
    } else if (h->nlmsg_type == RTM_NEWROUTE) {
        struct rtmsg *r = NLMSG_DATA(h);
        int oif = 0;
        size_t l = RTM_PAYLOAD(h);
        for (struct rtattr *a = RTM_RTA(r); RTA_OK(a, l); a = RTA_NEXT(a, l)) {
            if (a->rta_type == RTA_DST)
                inet_ntop(AF_INET, RTA_DATA(a), ip, sizeof ip);
            if (a->rta_type == RTA_PREFSRC)
                inet_ntop(AF_INET, RTA_DATA(a), src, sizeof src);
            if (a->rta_type == RTA_OIF)
                memcpy(&oif, RTA_DATA(a), 4);
        }
        if (oif == ix && r->rtm_table == RT_TABLE_MAIN && r->rtm_type == RTN_UNICAST)
            snprintf(out, max, "%s/%d<%s ", r->rtm_dst_len ? ip : "0", r->rtm_dst_len, src);
    }
    return out;
}

static const char *dump(int type)
{
    struct rtgenmsg *g = start(type, NLM_F_DUMP, sizeof(struct rtmsg));
    g->rtgen_family = AF_INET;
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
            char o[160];
            strncat(list, one(h, o, sizeof o), sizeof list - strlen(list) - 1);
        }
    }
}
#define ADDRS dump(RTM_GETADDR)
#define ROUTES dump(RTM_GETROUTE)

static int is(const char *what, const char *got, const char *want)
{
    if (strcmp(got, want) == 0)
        return 1;
    printf("addr4test: FAIL %s: \"%s\", wanted \"%s\"\n", what, got, want);
    bad = 1;
    return 0;
}

/* what the listener of RTMGRP_IPV4_IFADDR heard since the last time */
static const char *heard(void)
{
    list[0] = 0;
    static uint8_t b[32768];
    ssize_t n;
    while ((n = recv(ev, b, sizeof b, MSG_DONTWAIT)) > 0)
        for (struct nlmsghdr *h = (void *)b; NLMSG_OK(h, (size_t)n); h = NLMSG_NEXT(h, n)) {
            char o[160];
            strncat(list, one(h, o, sizeof o), sizeof list - strlen(list) - 1);
        }
    return list;
}

/* the source address a datagram to dst gets */
static const char *from(const char *dst)
{
    static char ip[16];
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(9), .sin_addr.s_addr = inet_addr(dst) };
    socklen_t l = sizeof to;
    if (connect(u, (void *)&to, sizeof to) < 0)
        snprintf(ip, sizeof ip, "errno %d", errno);
    else if (getsockname(u, (void *)&to, &l) == 0)
        inet_ntop(AF_INET, &to.sin_addr, ip, sizeof ip);
    close(u);
    return ip;
}

static int binds(const char *ip)
{
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = inet_addr(ip) };
    int r = bind(u, (void *)&a, sizeof a) == 0 ? 0 : errno;
    close(u);
    return r;
}

static const uint8_t peer_mac[6] = { 2, 0, 0, 0, 0, 9 };

/* an ARP packet of ours (from spa) for tpa; the next one it sends of kind op */
static void arp_put(int op, const char *spa, const char *tpa)
{
    uint8_t f[42] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    memcpy(f + 6, peer_mac, 6);
    memcpy(f + 12, "\x08\x06\0\1\x08\0\6\4\0", 9);
    f[21] = (uint8_t)op;
    memcpy(f + 22, peer_mac, 6);
    uint32_t a = inet_addr(spa), t = inet_addr(tpa);
    memcpy(f + 28, &a, 4), memcpy(f + 38, &t, 4);
    CHECK(write(tap, f, sizeof f) == sizeof f, "a frame written");
}

static void quiet(void)
{
    uint8_t f[2048];
    while (read(tap, f, sizeof f) > 0)
        ;
}

/* the next ARP frame out (op): "spa>tpa"; "" none in 300 ms */
static const char *arp_get(int op)
{
    static char t[40];
    uint8_t f[2048];
    struct pollfd p = { tap, POLLIN, 0 };
    while (poll(&p, 1, 300) == 1)
        if (read(tap, f, sizeof f) >= 42 && f[12] == 8 && f[13] == 6 && f[21] == op) {
            snprintf(t, sizeof t, "%d.%d.%d.%d>%d.%d.%d.%d", f[28], f[29], f[30], f[31], f[38], f[39], f[40], f[41]);
            return t;
        }
    return "";
}

static void say(const char *dst)
{
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(9), .sin_addr.s_addr = inet_addr(dst) };
    CHECK(sendto(u, "x", 1, 0, (void *)&to, sizeof to) == 1, "a datagram to %s", dst);
    close(u);
}

static int promote(int v)
{
    int fd = open("/proc/sys/net/ipv4/conf/ap0/promote_secondaries", O_WRONLY);
    int r = fd >= 0 && write(fd, v ? "1\n" : "0\n", 2) == 2;
    close(fd);
    return r;
}

static int s4;
static int io(unsigned long rq, const char *name, const char *ip, struct ifreq *r)
{
    memset(r, 0, sizeof *r);
    strcpy(r->ifr_name, name);
    struct sockaddr_in *a = (void *)&r->ifr_addr;
    a->sin_family = AF_INET;
    if (ip)
        a->sin_addr.s_addr = inet_addr(ip);
    return ioctl(s4, rq, r) == 0 ? 0 : errno;
}
static const char *ip_of(const struct ifreq *r)
{
    return inet_ntoa(((const struct sockaddr_in *)&r->ifr_addr)->sin_addr);
}

static void clear(void)
{
    for (int i = 0; i < 20 && *ADDRS; i++) {
        char ip[16];
        int plen;
        if (sscanf(list, "%15[^/]/%d", ip, &plen) == 2) {
            struct ifaddrmsg *m = start(RTM_DELADDR, 0, sizeof *m);
            m->ifa_family = AF_INET;
            m->ifa_prefixlen = (uint8_t)plen;
            m->ifa_index = (uint32_t)ix;
            aip(IFA_LOCAL, ip);
            go();
        }
    }
}

int main(void)
{
    struct ifreq r;
    if (unshare(CLONE_NEWNET) < 0)
        CHECK(0, "a network namespace");
    nl = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    ev = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    struct sockaddr_nl g = { .nl_family = AF_NETLINK, .nl_groups = RTMGRP_IPV4_IFADDR };
    s4 = socket(AF_INET, SOCK_DGRAM, 0);
    tap = open("/dev/net/tun", O_RDWR | O_NONBLOCK);
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "ap0");
    r.ifr_flags = IFF_TAP | IFF_NO_PI;
    CHECK(tap >= 0 && ioctl(tap, TUNSETIFF, &r) == 0 && bind(ev, (void *)&g, sizeof g) == 0, "a TAP");
    ix = (int)if_nametoindex("ap0");
    io(SIOCGIFFLAGS, "ap0", 0, &r);
    r.ifr_flags |= IFF_UP;
    CHECK(ioctl(s4, SIOCSIFFLAGS, &r) == 0, "up");
    is("none at first", ADDRS, "");

    /* several: one subnet's second is secondary, another subnet's is not */
    CHECK(ADD("10.1.0.1", 24, 0) == 0 && ADD("10.1.0.2", 24, 0) == 0 && ADD("10.2.0.1", 16, 0) == 0 &&
          ADD("10.1.0.3", 24, 0) == 0, "four addresses");
    is("heard", heard(), "10.1.0.1/24 10.1.0.2/24s 10.2.0.1/16 10.1.0.3/24s ");
    is("the four", ADDRS, "10.1.0.1/24 10.2.0.1/16 10.1.0.2/24s 10.1.0.3/24s ");
    is("a route a subnet", ROUTES, "10.1.0.0/24<10.1.0.1 10.2.0.0/16<10.2.0.1 ");
    CHECK(ADD("10.1.0.2", 24, 0) == -EEXIST, "again: EEXIST");
    CHECK(addr(RTM_NEWADDR, REPL, ix, "10.1.0.2", 24, 0) == 0, "replaced");
    CHECK(binds("10.1.0.1") == 0 && binds("10.1.0.3") == 0 && binds("10.2.0.1") == 0, "each is ours");
    CHECK(binds("10.1.0.4") == EADDRNOTAVAIL, "no other is");
    is("from, first subnet", from("10.1.0.9"), "10.1.0.1");
    is("from, second subnet", from("10.2.7.7"), "10.2.0.1");
    is("from, to our own", from("10.1.0.3"), "10.1.0.1");
    CHECK(route(RTM_NEWROUTE, EXCL, 0, 0, "10.2.0.254", 0, 0) == 0, "default by the second subnet's gateway");
    CHECK(route(RTM_NEWROUTE, EXCL, 0, 0, "10.2.0.254", 0, 0) == -EEXIST, "a second default: EEXIST (it took the first's place)");
    is("from, by the gateway", from("8.8.8.8"), "10.2.0.1");
    CHECK(route(RTM_NEWROUTE, REPL, 0, 0, "10.2.0.254", "10.1.0.3", 0) == 0, "default with a source");
    is("from, a route's source", from("8.8.8.8"), "10.1.0.3");
    CHECK(route(RTM_NEWROUTE, REPL, "10.9.0.0", 16, "10.2.0.254", "10.1.0.77", 0) == -EINVAL, "a source not ours: EINVAL");

    /* ARP: each address answered, as itself; asked from the right one */
    quiet();
    arp_put(1, "10.1.0.9", "10.1.0.3");
    is("ARP for a secondary", arp_get(2), "10.1.0.3>10.1.0.9");
    arp_put(1, "10.2.0.9", "10.2.0.1");
    is("ARP for the second subnet's", arp_get(2), "10.2.0.1>10.2.0.9");
    arp_put(1, "10.1.0.9", "10.1.0.4");
    is("ARP for no address of ours", arp_get(2), "");
    say("10.2.0.33");
    is("asking on the second subnet", arp_get(1), "10.2.0.1>10.2.0.33");

    /* a primary goes: its secondaries with it, and the routes from them */
    heard();
    CHECK(promote(0) && DEL("10.1.0.1", 24) == 0, "the primary deleted");
    is("its secondaries too", ADDRS, "10.2.0.1/16 ");
    heard();
    is("the route from one of them too", ROUTES, "10.2.0.0/16<10.2.0.1 ");
    CHECK(DEL("10.1.0.2", 24) == -EADDRNOTAVAIL, "not there: EADDRNOTAVAIL");
    CHECK(DEL("10.2.0.1", 24) == -EADDRNOTAVAIL, "another prefix length: EADDRNOTAVAIL");
    /* ... or the first of them takes its place */
    CHECK(ADD("10.1.0.1", 24, 0) == 0 && ADD("10.1.0.2", 24, 0) == 0 && ADD("10.1.0.3", 24, 0) == 0, "three again");
    CHECK(promote(1) && DEL("10.1.0.1", 24) == 0, "deleted, with promote_secondaries");
    is("one promoted", ADDRS, "10.2.0.1/16 10.1.0.2/24 10.1.0.3/24s ");
    is("from it now", from("10.1.0.9"), "10.1.0.2");
    promote(0);
    clear();
    is("none", ADDRS, "");
    is("and no routes", ROUTES, "");

    /* a peer: the route is to it */
    CHECK(ADD("10.3.0.1", 32, (&(struct opt){ .peer = "10.4.0.1" })) == 0, "a peer address");
    is("peer", ADDRS, "10.3.0.1/32>10.4.0.1 ");
    is("route to the peer", ROUTES, "10.4.0.1/32<10.3.0.1 ");
    is("from, to the peer", from("10.4.0.1"), "10.3.0.1");
    CHECK(connect(s4, (void *)&(struct sockaddr_in){ .sin_family = AF_INET, .sin_port = htons(9), .sin_addr.s_addr = inet_addr("10.3.0.2") },
                  sizeof(struct sockaddr_in)) == -1 && errno == ENETUNREACH, "no route to its own neighbours");
    clear();

    /* a /32 and a gateway on the link, as hosting providers give them: the
       gateway's ARP answer is taken though it is on no subnet of ours */
    CHECK(ADD("10.5.0.1", 32, 0) == 0, "a /32");
    is("no route of its own", ROUTES, "");
    CHECK(route(RTM_NEWROUTE, EXCL, "10.6.0.1", 32, 0, 0, ix) == 0 && route(RTM_NEWROUTE, EXCL, 0, 0, "10.6.0.1", 0, ix) == 0,
          "a gateway beyond");
    is("from the /32", from("8.8.8.8"), "10.5.0.1");
    quiet();
    say("8.8.8.8");
    is("asks for the gateway", arp_get(1), "10.5.0.1>10.6.0.1");
    arp_put(2, "10.6.0.1", "10.5.0.1");
    {
        uint8_t f[2048];
        struct pollfd p = { tap, POLLIN, 0 };
        int came = 0;
        while (!came && poll(&p, 1, 500) == 1)
            came = read(tap, f, sizeof f) >= 34 && f[12] == 8 && f[13] == 0 && memcmp(f + 30, "\x08\x08\x08\x08", 4) == 0;
        CHECK(came, "the datagram goes to it");
    }
    clear();
    route(RTM_DELROUTE, 0, 0, 0, 0, 0, 0);
    route(RTM_DELROUTE, 0, "10.6.0.1", 32, 0, 0, ix);

    /* lifetimes: counted down, and then gone, told */
    heard();
    CHECK(ADD("10.1.0.1", 24, (&(struct opt){ .valid = 100, .pref = 50 })) == 0, "a lifetime");
    ADDRS;
    CHECK(life[0] <= 50 && life[0] >= 48 && life[1] <= 100 && life[1] >= 98, "50 and 100 s (%u %u)", life[0], life[1]);
    CHECK(addr(RTM_NEWADDR, REPL, ix, "10.1.0.1", 24, (&(struct opt){ .valid = 1, .pref = 1 })) == 0, "made shorter");
    CHECK(ADD("10.2.0.1", 24, (&(struct opt){ .valid = 10, .pref = 11 })) == -EINVAL, "preferred beyond valid: EINVAL");
    CHECK(ADD("10.2.0.1", 24, 0) == 0, "one forever");
    heard();
    for (int i = 0; i < 60 && strstr(ADDRS, "10.1.0.1"); i++)
        usleep(100000);
    is("ran out", ADDRS, "10.2.0.1/24 ");
    is("told", heard(), "-10.1.0.1/24 ");
    clear();

    /* the subnet's route: not wanted, or deleted by itself */
    CHECK(ADD("10.1.0.1", 24, (&(struct opt){ .flags = IFA_F_NOPREFIXROUTE })) == 0, "noprefixroute");
    is("no route", ROUTES, "");
    char none[16];                      /* (MIPS has numbers of its own) */
    snprintf(none, sizeof none, "errno %d", ENETUNREACH);
    is("no route to it", from("10.1.0.9"), none);
    CHECK(ADD("10.2.0.1", 24, (&(struct opt){ .metric = 77 })) == 0 && *ROUTES, "with a metric");
    delproto = RTPROT_STATIC;
    CHECK(route(RTM_DELROUTE, 0, "10.2.0.0", 24, 0, 0, ix) == -ESRCH, "not of another protocol");
    delproto = 0;
    CHECK(route(RTM_NEWROUTE, EXCL, "10.9.0.0", 16, "10.2.0.254", 0, 0) == 0 &&
          route(RTM_DELROUTE, 0, "10.9.0.0", 16, "10.2.0.253", 0, 0) == -ESRCH &&
          route(RTM_DELROUTE, 0, "10.9.0.0", 16, "10.2.0.254", 0, 0) == 0, "a route deleted by its own gateway only");
    CHECK(route(RTM_DELROUTE, 0, "10.2.0.0", 24, 0, 0, ix) == 0, "the subnet's route deleted");
    is("gone", ROUTES, "");
    CHECK(route(RTM_DELROUTE, 0, "10.2.0.0", 24, 0, 0, ix) == -ESRCH, "once");
    clear();

    /* the ioctls and labels */
    CHECK(io(SIOCSIFADDR, "ap0", "10.7.0.1", &r) == 0, "SIOCSIFADDR");
    is("its class's mask", ADDRS, "10.7.0.1/8 ");
    CHECK(io(SIOCSIFNETMASK, "ap0", "255.255.255.0", &r) == 0 && io(SIOCGIFBRDADDR, "ap0", 0, &r) == 0, "SIOCSIFNETMASK");
    is("the broadcast follows", ip_of(&r), "10.7.0.255");
    CHECK(io(SIOCSIFADDR, "ap0:1", "10.8.0.1", &r) == 0 && io(SIOCSIFNETMASK, "ap0:1", "255.255.0.0", &r) == 0, "ap0:1");
    is("both", ADDRS, "10.7.0.1/24 10.8.0.1/16=ap0:1 ");
    CHECK(io(SIOCGIFADDR, "ap0:1", 0, &r) == 0 && strcmp(ip_of(&r), "10.8.0.1") == 0, "ap0:1's address");
    CHECK(io(SIOCGIFADDR, "ap0", 0, &r) == 0 && strcmp(ip_of(&r), "10.7.0.1") == 0, "ap0's address");
    CHECK(io(SIOCGIFADDR, "ap0:2", 0, &r) == EADDRNOTAVAIL, "ap0:2: EADDRNOTAVAIL");
    struct ifreq rs[8];
    struct ifconf c = { .ifc_len = sizeof rs, .ifc_req = rs };
    int two = 0;
    CHECK(ioctl(s4, SIOCGIFCONF, &c) == 0, "SIOCGIFCONF");
    for (int i = 0; i < c.ifc_len / (int)sizeof rs[0]; i++)
        two += (strcmp(rs[i].ifr_name, "ap0") == 0 && strcmp(ip_of(&rs[i]), "10.7.0.1") == 0) ||
               (strcmp(rs[i].ifr_name, "ap0:1") == 0 && strcmp(ip_of(&rs[i]), "10.8.0.1") == 0);
    CHECK(two == 2, "both in SIOCGIFCONF (%d)", two);
    CHECK(io(SIOCSIFADDR, "ap0", "10.7.0.2", &r) == 0, "another in its place");
    is("in its place", ADDRS, "10.8.0.1/16=ap0:1 10.7.0.2/8 ");
    io(SIOCGIFFLAGS, "ap0:1", 0, &r);
    r.ifr_flags &= ~IFF_UP;
    CHECK(ioctl(s4, SIOCSIFFLAGS, &r) == 0, "ap0:1 down");
    is("it alone goes", ADDRS, "10.7.0.2/8 ");
    CHECK(io(SIOCSIFADDR, "ap0", "0.0.0.0", &r) == 0, "0.0.0.0");
    is("none left", ADDRS, "");

    /* lo's own: an address there is this host's */
    CHECK(io(SIOCSIFFLAGS, "lo", 0, &r) == 0, "lo");
    io(SIOCGIFFLAGS, "lo", 0, &r);
    r.ifr_flags |= IFF_UP;
    CHECK(ioctl(s4, SIOCSIFFLAGS, &r) == 0 && addr(RTM_NEWADDR, EXCL, 1, "10.10.0.1", 32, 0) == 0, "an address on lo");
    CHECK(binds("10.10.0.1") == 0, "ours");
    is("from it to itself", from("10.10.0.1"), "10.10.0.1");
    {
        int a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in me = { .sin_family = AF_INET, .sin_port = htons(7777), .sin_addr.s_addr = inet_addr("10.10.0.1") };
        struct pollfd p = { a, POLLIN, 0 };
        CHECK(bind(a, (void *)&me, sizeof me) == 0 && sendto(b, "x", 1, 0, (void *)&me, sizeof me) == 1 && poll(&p, 1, 1000) == 1,
              "a datagram to it arrives");
        close(a);
        close(b);
    }
    CHECK(addr(RTM_DELADDR, 0, 1, "10.10.0.1", 32, 0) == 0 && binds("10.10.0.1") == EADDRNOTAVAIL, "gone from lo");

    /* rules: their protocol kept; a selector that cannot be done is not
       left out of the rule (Linux does this one: uid ranges) */
    struct fib_rule_hdr *f = start(RTM_NEWRULE, NLM_F_CREATE | NLM_F_EXCL, sizeof *f);
    f->family = AF_INET, f->action = FR_ACT_TO_TBL, f->table = 99;
    a32(FRA_PRIORITY, 500);
    uint8_t proto = 16;
    put(FRA_PROTOCOL, &proto, 1);
    CHECK(go() == 0, "a rule with a protocol");
    f = start(RTM_NEWRULE, NLM_F_CREATE | NLM_F_EXCL, sizeof *f);
    f->family = AF_INET, f->action = FR_ACT_TO_TBL, f->table = 99;
    a32(FRA_PRIORITY, 501);
    uint32_t uids[2] = { 5, 6 };
    put(FRA_UID_RANGE, uids, sizeof uids);
    int e = go();
    CHECK(e == 0 || e == -EOPNOTSUPP, "a uid range: done, or refused (%d)", e);
    if (!bad)
        printf("addr4test: ok\n");
    return bad;
}

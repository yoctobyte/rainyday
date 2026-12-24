/* Rainyday: what a policy routing rule may ask of a packet beside its mark
   (fibtest): source, destination, the interface it came in on or is bound
   to, TOS, protocol, ports, the sender's uid; IPv4 and IPv6. Two TUNs, ra0
   (the default route) and rb0 (table 77's); each rule sends to table 77 the
   packets it is for, and others not. Dumped as they were given; deleted by
   what they ask; what cannot be done is refused. Root. "ruletest: ok".
   The same on Linux. */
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
#include <sys/wait.h>
#include <unistd.h>

static int bad, nl, fa, fb, ia, ib;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("ruletest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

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
    if (fam(a) == AF_INET6)
        a32(IFA_FLAGS, IFA_F_NODAD);
    put_ip(IFA_LOCAL, a);
    put_ip(IFA_ADDRESS, a);
    return go();
}

static int deflt(int family, uint32_t table, int ix)
{
    struct rtmsg *r = start(RTM_NEWROUTE, NLM_F_CREATE, sizeof *r);
    r->rtm_family = (uint8_t)family;
    r->rtm_type = RTN_UNICAST;
    r->rtm_protocol = RTPROT_STATIC;
    r->rtm_scope = family == AF_INET ? RT_SCOPE_LINK : RT_SCOPE_UNIVERSE;
    a32(RTA_TABLE, table);
    a32(RTA_OIF, (uint32_t)ix);
    return go();
}

struct ask {
    const char *from, *to, *iif, *oif;
    int flen, tlen, tos, proto, sport[2], dport[2], uid[2], invert;
};

static int rule(int type, int family, const struct ask *k)
{
    struct fib_rule_hdr *f = start(type, type == RTM_NEWRULE ? NLM_F_CREATE | NLM_F_EXCL : 0, sizeof *f);
    f->family = (uint8_t)family;
    f->action = FR_ACT_TO_TBL;
    f->table = 77;
    f->tos = (uint8_t)k->tos;
    f->flags = k->invert ? FIB_RULE_INVERT : 0;
    a32(FRA_PRIORITY, 100);
    if (k->from)
        put_ip(FRA_SRC, k->from), f->src_len = (uint8_t)k->flen;
    if (k->to)
        put_ip(FRA_DST, k->to), f->dst_len = (uint8_t)k->tlen;
    if (k->iif)
        put(FRA_IIFNAME, k->iif, strlen(k->iif) + 1);
    if (k->oif)
        put(FRA_OIFNAME, k->oif, strlen(k->oif) + 1);
    uint8_t p = (uint8_t)k->proto;
    if (p)
        put(FRA_IP_PROTO, &p, 1);
    struct fib_rule_port_range sp = { (uint16_t)k->sport[0], (uint16_t)k->sport[1] }, dp = { (uint16_t)k->dport[0], (uint16_t)k->dport[1] };
    if (sp.start)
        put(FRA_SPORT_RANGE, &sp, sizeof sp);
    if (dp.start)
        put(FRA_DPORT_RANGE, &dp, sizeof dp);
    struct fib_rule_uid_range u = { (uint32_t)k->uid[0], (uint32_t)k->uid[1] };
    if (u.end)
        put(FRA_UID_RANGE, &u, sizeof u);
    return go();
}

/* the rule of priority 100 as dumped, its attributes compared with k's */
static int shown(int family, const struct ask *k)
{
    struct fib_rule_hdr *f = start(RTM_GETRULE, NLM_F_DUMP, sizeof *f);
    f->family = (uint8_t)family;
    ((struct nlmsghdr *)req)->nlmsg_len = (uint32_t)rlen;
    send(nl, req, rlen, 0);
    int ok = 0;
    for (;;) {
        static uint8_t b[16384];
        ssize_t n = recv(nl, b, sizeof b, 0);
        if (n <= 0)
            return ok;
        for (struct nlmsghdr *h = (void *)b; NLMSG_OK(h, (size_t)n); h = NLMSG_NEXT(h, n)) {
            if (h->nlmsg_type == NLMSG_DONE || h->nlmsg_type == NLMSG_ERROR)
                return ok;
            f = NLMSG_DATA(h);
            uint32_t prio = 0;
            struct fib_rule_port_range sp = { 0, 0 }, dp = { 0, 0 };
            struct fib_rule_uid_range u = { 0, 0 };
            char src[64] = "", dst[64] = "", iif[20] = "", oif[20] = "";
            int proto = 0;
            size_t l = h->nlmsg_len - NLMSG_LENGTH(sizeof *f);
            for (struct rtattr *a = (void *)((uint8_t *)f + NLMSG_ALIGN(sizeof *f)); RTA_OK(a, l); a = RTA_NEXT(a, l))
                switch (a->rta_type) {
                case FRA_PRIORITY: memcpy(&prio, RTA_DATA(a), 4); break;
                case FRA_SRC: inet_ntop(family, RTA_DATA(a), src, sizeof src); break;
                case FRA_DST: inet_ntop(family, RTA_DATA(a), dst, sizeof dst); break;
                case FRA_IIFNAME: snprintf(iif, sizeof iif, "%s", (char *)RTA_DATA(a)); break;
                case FRA_OIFNAME: snprintf(oif, sizeof oif, "%s", (char *)RTA_DATA(a)); break;
                case FRA_IP_PROTO: proto = *(uint8_t *)RTA_DATA(a); break;
                case FRA_SPORT_RANGE: memcpy(&sp, RTA_DATA(a), 4); break;
                case FRA_DPORT_RANGE: memcpy(&dp, RTA_DATA(a), 4); break;
                case FRA_UID_RANGE: memcpy(&u, RTA_DATA(a), 8); break;
                }
            if (prio == 100)
                ok = strcmp(src, k->from ? k->from : "") == 0 && strcmp(dst, k->to ? k->to : "") == 0 && f->src_len == k->flen &&
                     f->dst_len == k->tlen && f->tos == k->tos && strcmp(iif, k->iif ? k->iif : "") == 0 &&
                     strcmp(oif, k->oif ? k->oif : "") == 0 && proto == k->proto && sp.start == k->sport[0] && sp.end == k->sport[1] &&
                     dp.start == k->dport[0] && dp.end == k->dport[1] && (!k->uid[1] || ((int)u.start == k->uid[0] && (int)u.end == k->uid[1])) &&
                     !(f->flags & FIB_RULE_INVERT) == !k->invert;
        }
    }
}

static int tun(const char *name, int *ix)
{
    int fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK), s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, name);
    r.ifr_flags = IFF_TUN | IFF_NO_PI;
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

struct way { const char *src, *dev; int sport, dport, tos, tcp, uid, conn; };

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

static char where(const char *dst, struct way w)
{
    uint8_t p[2048];
    while (read(fa, p, sizeof p) > 0 || read(fb, p, sizeof p) > 0)
        ;
    fflush(stdout);
    pid_t c = fork();
    if (c == 0) {
        if (w.uid && setresuid((uid_t)w.uid, (uid_t)w.uid, (uid_t)w.uid))
            _exit(1);
        int six = fam(dst) == AF_INET6;
        int s = socket(six ? AF_INET6 : AF_INET, (w.tcp ? SOCK_STREAM : SOCK_DGRAM) | SOCK_NONBLOCK, 0);
        struct sockaddr_storage a;
        socklen_t l;
        if (w.dev && setsockopt(s, SOL_SOCKET, SO_BINDTODEVICE, w.dev, strlen(w.dev) + 1))
            _exit(2);
        if (w.tos && setsockopt(s, six ? IPPROTO_IPV6 : IPPROTO_IP, six ? IPV6_TCLASS : IP_TOS, &w.tos, sizeof w.tos))
            _exit(3);
        if (w.src || w.sport) {
            l = sa(&a, w.src ? w.src : six ? "::" : "0.0.0.0", w.sport);
            if (bind(s, (void *)&a, l))
                _exit(4);
        }
        l = sa(&a, dst, w.dport ? w.dport : 9);
        if (w.tcp || w.conn)
            _exit((connect(s, (void *)&a, l) && errno != EINPROGRESS) || (w.conn && send(s, "x", 1, 0) != 1) ? 5 : 0);
        _exit(sendto(s, "x", 1, 0, (void *)&a, l) == 1 ? 0 : 6);
    }
    char r = out(dst);
    int st = 0;
    waitpid(c, &st, 0);
    return st ? (char)('0' + (WEXITSTATUS(st) & 7)) : r;
}

/* rule k sends yes by table 77 (rb0) and leaves no to main (ra0) */
static void only(const char *what, const char *dst, struct ask k, struct way yes, struct way no)
{
    int family = fam(dst);
    int e = rule(RTM_NEWRULE, family, &k);
    CHECK(e == 0, "%s, v%d: the rule (%d)", what, family == AF_INET ? 4 : 6, e);
    if (e)
        return;
    CHECK(rule(RTM_NEWRULE, family, &k) == -EEXIST, "%s, v%d: again: EEXIST", what, family == AF_INET ? 4 : 6);
    CHECK(shown(family, &k), "%s, v%d: dumped as given", what, family == AF_INET ? 4 : 6);
    char y = where(dst, yes), n = where(dst, no);
    CHECK(y == 'b' && n == 'a', "%s, v%d: %c and %c, wanted b and a", what, family == AF_INET ? 4 : 6, y ? y : '-', n ? n : '-');
    CHECK(rule(RTM_DELRULE, family, &k) == 0 && !shown(family, &k), "%s, v%d: deleted", what, family == AF_INET ? 4 : 6);
}

int main(void)
{
    if (unshare(CLONE_NEWNET))
        CHECK(0, "a network namespace");
    nl = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    fa = tun("ra0", &ia);
    fb = tun("rb0", &ib);
    CHECK(nl >= 0 && fa >= 0 && fb >= 0, "netlink and two TUNs");
    CHECK(addr(ia, "10.60.0.1", 24) == 0 && addr(ia, "10.60.1.1", 24) == 0 && addr(ib, "10.61.0.1", 24) == 0 &&
          addr(ia, "fd60::1", 64) == 0 && addr(ia, "fd60:1::1", 64) == 0 && addr(ib, "fd61::1", 64) == 0, "addresses");
    CHECK(deflt(AF_INET, 254, ia) == 0 && deflt(AF_INET, 77, ib) == 0 && deflt(AF_INET6, 254, ia) == 0 &&
          deflt(AF_INET6, 77, ib) == 0, "the two tables' defaults");
    for (int six = 0; six < 2; six++) {
        const char *to = six ? "2001:db8::7" : "192.0.2.7", *s1 = six ? "fd60::1" : "10.60.0.1", *s2 = six ? "fd60:1::1" : "10.60.1.1";
        const char *n2 = six ? "fd60:1::" : "10.60.1.0", *near = six ? "2001:db8::" : "192.0.2.0", *far = six ? "2001:db9::7" : "192.0.3.7";
        CHECK(where(to, (struct way){ 0 }) == 'a', "no rule: main");
        only("from", to, (struct ask){ .from = n2, .flen = six ? 64 : 24 }, (struct way){ .src = s2 }, (struct way){ .src = s1 });
        only("from, tcp", to, (struct ask){ .from = n2, .flen = six ? 64 : 24 }, (struct way){ .src = s2, .tcp = 1 }, (struct way){ .src = s1, .tcp = 1 });
        /* a source not chosen by the socket is not known yet when the route is */
        only("from, unbound", to, (struct ask){ .from = s1, .flen = six ? 128 : 32 }, (struct way){ .src = s1 }, (struct way){ 0 });
        only("not from", to, (struct ask){ .from = n2, .flen = six ? 64 : 24, .invert = 1 }, (struct way){ .src = s1 }, (struct way){ .src = s2 });
        only("sport", to, (struct ask){ .sport = { 5000, 5010 }, .proto = 17 }, (struct way){ .sport = 5005 }, (struct way){ .sport = 5011 });
        only("dport", to, (struct ask){ .dport = { 53, 53 } }, (struct way){ .dport = 53 }, (struct way){ .dport = 54 });
        only("dport, connected", to, (struct ask){ .dport = { 53, 53 } }, (struct way){ .dport = 53, .conn = 1 }, (struct way){ .dport = 54, .conn = 1 });
        only("dport, tcp", to, (struct ask){ .dport = { 80, 443 }, .proto = 6 }, (struct way){ .dport = 443, .tcp = 1 }, (struct way){ .dport = 443 });
        only("ipproto", to, (struct ask){ .proto = 6 }, (struct way){ .tcp = 1 }, (struct way){ 0 });
        only("uidrange", to, (struct ask){ .uid = { 1000, 1005 } }, (struct way){ .uid = 1005 }, (struct way){ .uid = 1006 });
        only("uidrange, tcp", to, (struct ask){ .uid = { 1000, 1005 } }, (struct way){ .uid = 1000, .tcp = 1 }, (struct way){ .tcp = 1 });
        only("tos", to, (struct ask){ .tos = 0x10 }, (struct way){ .tos = 0x10 }, (struct way){ 0 });
        only("iif lo", to, (struct ask){ .iif = "lo", .dport = { 7, 7 } }, (struct way){ .dport = 7 }, (struct way){ 0 });
        struct ask t = { .to = near, .tlen = six ? 32 : 24 };
        CHECK(rule(RTM_NEWRULE, fam(to), &t) == 0 && shown(fam(to), &t) && where(to, (struct way){ 0 }) == 'b' &&
              where(far, (struct way){ 0 }) == 'a' && rule(RTM_DELRULE, fam(to), &t) == 0, "to, %s", to);
        /* bound to rb0: main has no route by it but its own subnet's; the rule is for it alone */
        struct ask o = { .oif = "rb0" };
        CHECK(rule(RTM_NEWRULE, fam(to), &o) == 0 && shown(fam(to), &o) && where(to, (struct way){ .dev = "rb0" }) == 'b' &&
              where(to, (struct way){ 0 }) == 'a' && rule(RTM_DELRULE, fam(to), &o) == 0, "oif, %s", to);
        struct ask gone = { .iif = "none0" };
        CHECK(rule(RTM_NEWRULE, fam(to), &gone) == 0 && where(to, (struct way){ 0 }) == 'a' && rule(RTM_DELRULE, fam(to), &gone) == 0,
              "an interface that is not there, %s", to);
        CHECK(rule(RTM_NEWRULE, fam(to), &(struct ask){ .dport = { 9, 5 } }) == -EINVAL, "ports the wrong way round: EINVAL");
        CHECK(rule(RTM_NEWRULE, fam(to), &(struct ask){ .uid = { 9, 5 } }) == -EINVAL, "uids the wrong way round: EINVAL");
        /* deleted by what it asks, not by another's */
        CHECK(rule(RTM_NEWRULE, fam(to), &(struct ask){ .dport = { 5, 9 } }) == 0 &&
              rule(RTM_DELRULE, fam(to), &(struct ask){ .dport = { 5, 8 } }) == -ENOENT &&
              rule(RTM_DELRULE, fam(to), &(struct ask){ .dport = { 5, 9 } }) == 0, "deleted by its own ports only");
    }
    /* forwarded: iif is where it came in, from its sender */
    int f = open("/proc/sys/net/ipv4/ip_forward", O_WRONLY);
    CHECK(f >= 0 && write(f, "1", 1) == 1, "ip_forward");
    close(f);
    uint8_t p[28] = { 0x45, 0, 0, 28, 0, 1, 0, 0, 64, 17, 0, 0, 10, 60, 0, 9, 198, 51, 100, 7, 0, 5, 0, 6, 0, 8, 0, 0 };
    uint32_t sum = 0;
    for (int i = 0; i < 20; i += 2)
        sum += (uint32_t)(p[i] << 8 | p[i + 1]);
    sum = (sum & 0xFFFF) + (sum >> 16);
    p[10] = (uint8_t)(~sum >> 8), p[11] = (uint8_t)~sum;
    struct ask in[] = { { .iif = "ra0" }, { .from = "10.60.0.9", .flen = 32 }, { .iif = "lo" }, { .iif = "rb0" }, { .dport = { 6, 6 } } };
    for (int i = 0; i < 5; i++) {
        CHECK(rule(RTM_NEWRULE, AF_INET, &in[i]) == 0 && write(fa, p, sizeof p) == sizeof p, "a packet in on ra0");
        char w = out("198.51.100.7");
        CHECK(w == (i == 2 || i == 3 ? 'a' : 'b'), "forwarded, rule %d: %c", i, w ? w : '-');
        rule(RTM_DELRULE, AF_INET, &in[i]);
    }
    if (!bad)
        printf("ruletest: ok\n");
    return bad;
}

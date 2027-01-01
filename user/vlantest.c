/* Rainyday: VLAN and dummy interfaces (net/vlan.c) and ip neigh's entries.
   ta0, a TAP: what goes out of v5 (VLAN 5 on it) is read there with its
   tag, a full 1500 bytes too; a tagged ARP request is answered tagged, one
   for a VLAN not made is not; up and down with ta0, gone with it. du0, a
   dummy: sends are counted and go nowhere. A neighbour set stays as set,
   whatever ARP says. What is refused. Root. "vlantest: ok". The same on
   Linux. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_addr.h>
#include <linux/if_tun.h>
#include <linux/netlink.h>
#include <linux/if_link.h>
#include <linux/neighbour.h>
#include <linux/if_ether.h>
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

static int bad, nl, ta, it;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("vlantest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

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

/* ip link add [link LINK] name NAME type KIND [id ID] */
static int link_add(const char *name, const char *kind, int link, int id, int proto)
{
    start(RTM_NEWLINK, NLM_F_CREATE | NLM_F_EXCL, sizeof(struct ifinfomsg));
    if (link)
        a32(IFLA_LINK, (uint32_t)link);
    put(IFLA_IFNAME, name, strlen(name) + 1);
    size_t li = NLMSG_ALIGN(rlen);
    put(IFLA_LINKINFO, "", 0);
    put(IFLA_INFO_KIND, kind, strlen(kind));
    if (id >= 0) {
        size_t da = NLMSG_ALIGN(rlen);
        uint16_t v = (uint16_t)id, p = htons((uint16_t)proto);
        put(IFLA_INFO_DATA, "", 0);
        put(IFLA_VLAN_ID, &v, 2);
        if (proto)
            put(IFLA_VLAN_PROTOCOL, &p, 2);
        ((struct rtattr *)(req + da))->rta_len = (uint16_t)(rlen - da);
    }
    ((struct rtattr *)(req + li))->rta_len = (uint16_t)(rlen - li);
    return go();
}

static int link_set(int ix, int up)
{
    struct ifinfomsg *i = start(RTM_NEWLINK, 0, sizeof *i);
    i->ifi_index = ix;
    i->ifi_change = IFF_UP;
    i->ifi_flags = up ? IFF_UP : 0;
    return go();
}

static int link_del(int ix)
{
    struct ifinfomsg *i = start(RTM_DELLINK, 0, sizeof *i);
    i->ifi_index = ix;
    return go();
}

static int mtu(int ix, uint32_t v)
{
    struct ifinfomsg *i = start(RTM_NEWLINK, 0, sizeof *i);
    i->ifi_index = ix;
    a32(IFLA_MTU, v);
    return go();
}

/* what there is of interface ix */
static struct { unsigned flags; int link, id; char kind[16]; uint64_t tx; uint8_t mac[6]; } L;
static int look(int ix)
{
    memset(&L, 0, sizeof L);
    struct ifinfomsg *i = start(RTM_GETLINK, 0, sizeof *i);
    i->ifi_index = ix;
    ((struct nlmsghdr *)req)->nlmsg_len = (uint32_t)rlen;
    send(nl, req, rlen, 0);
    static uint8_t b[16384];
    ssize_t n = recv(nl, b, sizeof b, 0);
    struct nlmsghdr *h = (void *)b;
    if (n <= 0 || h->nlmsg_type != RTM_NEWLINK)
        return 0;
    i = NLMSG_DATA(h);
    L.flags = i->ifi_flags;
    int l = (int)IFLA_PAYLOAD(h);
    for (struct rtattr *a = IFLA_RTA(i); RTA_OK(a, l); a = RTA_NEXT(a, l)) {
        if (a->rta_type == IFLA_LINK) memcpy(&L.link, RTA_DATA(a), 4);
        if (a->rta_type == IFLA_ADDRESS) memcpy(L.mac, RTA_DATA(a), 6);
        if (a->rta_type == IFLA_STATS64) memcpy(&L.tx, (uint8_t *)RTA_DATA(a) + 8, 8);
        if ((a->rta_type & 0x3fff) != IFLA_LINKINFO)
            continue;
        int k = (int)RTA_PAYLOAD(a);
        for (struct rtattr *q = RTA_DATA(a); RTA_OK(q, k); q = RTA_NEXT(q, k)) {
            if (q->rta_type == IFLA_INFO_KIND) strncpy(L.kind, RTA_DATA(q), sizeof L.kind - 1);
            if ((q->rta_type & 0x3fff) != IFLA_INFO_DATA)
                continue;
            int d = (int)RTA_PAYLOAD(q);
            for (struct rtattr *x = RTA_DATA(q); RTA_OK(x, d); x = RTA_NEXT(x, d))
                if (x->rta_type == IFLA_VLAN_ID) L.id = *(uint16_t *)RTA_DATA(x);
        }
    }
    return 1;
}

static int neigh(int type, int flags, int ix, const char *ip, const uint8_t *mac)
{
    struct ndmsg *m = start(type, flags, sizeof *m);
    m->ndm_family = (uint8_t)fam(ip);
    m->ndm_ifindex = ix;
    m->ndm_state = NUD_PERMANENT;
    put_ip(NDA_DST, ip);
    if (mac)
        put(NDA_LLADDR, mac, 6);
    return go();
}

static uint8_t f[2048];
/* the next frame out of ta0 of that type, inside VLAN id (0: untagged): its length, or 0 */
static int frame(int id, int type)
{
    struct pollfd p = { .fd = ta, .events = POLLIN };
    while (poll(&p, 1, 300) > 0) {
        int n = (int)read(ta, f, sizeof f), at = 12;
        int t = f[12] << 8 | f[13], v = 0;
        if (t == 0x8100 || t == 0x88A8)
            v = (f[14] & 15) << 8 | f[15], at = 16, t = f[16] << 8 | f[17];
        if (t == 0x86DD && f[at + 2 + 6] == 58)
            continue;                   /* the kernel's own ICMPv6 (router solicitations...), at any time */
        if (v == id && t == type && (at == 16) == (id != 0))
            return n;
    }
    return 0;
}

static int say(const char *dst, size_t n)
{
    static char b[2048];
    int s = socket(fam(dst), SOCK_DGRAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(9) };
    struct sockaddr_in6 a6 = { .sin6_family = AF_INET6, .sin6_port = htons(9) };
    inet_pton(fam(dst), dst, fam(dst) == AF_INET ? (void *)&a.sin_addr : (void *)&a6.sin6_addr);
    int r = fam(dst) == AF_INET ? sendto(s, b, n, 0, (void *)&a, sizeof a) == (ssize_t)n
                                : sendto(s, b, n, 0, (void *)&a6, sizeof a6) == (ssize_t)n;
    close(s);
    return r;
}

/* an ARP packet in by ta0, tagged id: op, from ip (mac), for to */
static void arp(int id, int op, const char *ip, const uint8_t *mac, const char *to, const uint8_t *dst)
{
    uint8_t b[64] = { 0 };
    memcpy(b, dst, 6), memcpy(b + 6, mac, 6);
    b[12] = 0x81, b[14] = (uint8_t)(id >> 8), b[15] = (uint8_t)id, b[16] = 8, b[17] = 6;
    b[19] = 1, b[20] = 8, b[22] = 6, b[23] = 4, b[25] = (uint8_t)op;
    memcpy(b + 26, mac, 6), inet_pton(AF_INET, ip, b + 32);
    memcpy(b + 36, op == 2 ? dst : (const uint8_t[6]){ 0 }, 6), inet_pton(AF_INET, to, b + 42);
    CHECK(write(ta, b, sizeof b) == sizeof b, "a frame into ta0");
}

int main(void)
{
    static const uint8_t ma[6] = { 2, 0, 0, 0, 0, 0xA1 }, mb[6] = { 2, 0, 0, 0, 0, 0xB2 }, all[6] = { 255, 255, 255, 255, 255, 255 };
    if (unshare(CLONE_NEWNET))
        CHECK(0, "a network namespace");
    nl = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    ta = open("/dev/net/tun", O_RDWR);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "ta0");
    r.ifr_flags = IFF_TAP | IFF_NO_PI;
    CHECK(ioctl(ta, TUNSETIFF, &r) == 0, "a TAP");
    it = (int)if_nametoindex("ta0");

    CHECK(link_add("v5", "vlan", it, 5, 0) == 0, "v5: VLAN 5 on ta0");
    int v5 = (int)if_nametoindex("v5");
    CHECK(link_add("v6", "vlan", it, 5, 0) == -EEXIST, "VLAN 5 again: EEXIST");
    CHECK(link_add("v6", "vlan", it, 4095, 0) == -ERANGE, "4095: ERANGE");
    CHECK(link_add("v6", "vlan", 0, 6, 0) == -EINVAL, "on nothing: EINVAL");
    CHECK(link_add("v6", "vlan", 999, 6, 0) == -ENODEV, "on none there: ENODEV");
    CHECK(link_add("v6", "vlan", it, -1, 0) == -EINVAL, "no number: EINVAL");
    CHECK(link_add("v6", "vlan", it, 6, 0x1234) == -EPROTONOSUPPORT, "another protocol");
    CHECK(link_add("v8", "vlan", it, 5, 0x88A8) == 0, "802.1ad's VLAN 5 beside it");
    CHECK(look(it), "ta0");
    uint8_t mt[6];
    memcpy(mt, L.mac, 6);
    CHECK(look(v5) && L.link == it && L.id == 5 && !strcmp(L.kind, "vlan") && !memcmp(L.mac, mt, 6), "v5 shown: on %d, id %d, %s",
          L.link, L.id, L.kind);
    CHECK(link_set(v5, 1) == -ENETDOWN, "up while ta0 is down: ENETDOWN");
    CHECK(link_set(it, 1) == 0 && look(v5) && (L.flags & IFF_UP), "ta0 up: v5 with it");
    CHECK(mtu(v5, 1501) != 0 && mtu(v5, 1500) == 0, "its MTU: ta0's at most");
    CHECK(addr(v5, "10.70.5.1", 24) == 0 && addr(v5, "fd70::1", 64) == 0, "addresses");

    /* neighbours */
    CHECK(neigh(RTM_NEWNEIGH, NLM_F_REPLACE, v5, "10.70.5.2", ma) == -ENOENT, "one changed that is not there: ENOENT");
    CHECK(neigh(RTM_NEWNEIGH, NLM_F_CREATE | NLM_F_EXCL, v5, "10.70.5.8", 0) == -EINVAL, "permanent without an address: EINVAL");
    CHECK(neigh(RTM_NEWNEIGH, NLM_F_CREATE | NLM_F_EXCL, v5, "10.70.5.2", ma) == 0, "10.70.5.2 at a1");
    CHECK(neigh(RTM_NEWNEIGH, NLM_F_CREATE | NLM_F_EXCL, v5, "10.70.5.2", mb) == -EEXIST, "again: EEXIST");
    CHECK(neigh(RTM_NEWNEIGH, NLM_F_CREATE | NLM_F_EXCL, v5, "fd70::2", mb) == 0, "fd70::2 at b2");
    CHECK(say("10.70.5.2", 100) && frame(5, 0x0800) == 14 + 4 + 28 + 100 && !memcmp(f, ma, 6) && !memcmp(f + 6, mt, 6), "to a1, tagged 5, without asking");
    CHECK(say("fd70::2", 100) && frame(5, 0x86DD) == 14 + 4 + 48 + 100 && !memcmp(f, mb, 6), "IPv6: to b2");
    CHECK(say("10.70.5.2", 1472) && frame(5, 0x0800) == 1518, "1500 bytes and the tag");
    arp(5, 2, "10.70.5.2", mb, "10.70.5.1", mt);
    CHECK(say("10.70.5.2", 10) && frame(5, 0x0800) && !memcmp(f, ma, 6), "ARP says b2: it stays a1");
    CHECK(neigh(RTM_NEWNEIGH, NLM_F_CREATE | NLM_F_REPLACE, v5, "10.70.5.2", mb) == 0 && say("10.70.5.2", 10) && frame(5, 0x0800) &&
          !memcmp(f, mb, 6), "replaced: b2");
    CHECK(neigh(RTM_DELNEIGH, 0, v5, "10.70.5.9", 0) == -ENOENT, "one deleted that is not there: ENOENT");
    CHECK(neigh(RTM_DELNEIGH, 0, v5, "10.70.5.2", 0) == 0 && say("10.70.5.2", 10) && frame(5, 0x0806), "deleted: asked for");

    /* in by the tag */
    arp(5, 1, "10.70.5.3", ma, "10.70.5.1", all);
    int got = 0;
    while (!got && frame(5, 0x0806))
        got = f[25] == 2 && !memcmp(f, ma, 6);
    CHECK(got, "an ARP request in VLAN 5: answered there");
    arp(7, 1, "10.70.5.4", ma, "10.70.5.1", all);
    CHECK(!frame(7, 0x0806), "VLAN 7: nobody's");

    CHECK(link_set(it, 0) == 0 && look(v5) && !(L.flags & IFF_UP), "ta0 down: v5 with it");
    link_set(it, 1);

    /* a dummy */
    CHECK(link_add("du0", "dummy", 0, -1, 0) == 0, "du0: a dummy");
    int du = (int)if_nametoindex("du0");
    CHECK(link_add("du0", "dummy", 0, -1, 0) == -EEXIST, "again: EEXIST");
    CHECK(addr(du, "10.71.0.1", 24) == 0 && link_set(du, 1) == 0, "its address, up");
    CHECK(look(du) && !strcmp(L.kind, "dummy") && (L.flags & (IFF_UP | IFF_NOARP | IFF_BROADCAST)) == (IFF_UP | IFF_NOARP | IFF_BROADCAST),
          "shown: %s, flags %x", L.kind, L.flags);
    uint64_t was = L.tx;
    CHECK(say("10.71.0.9", 10) && say("10.71.0.9", 10) && look(du) && L.tx >= was + 2, "two packets into it: counted");
    CHECK(link_del(du) == 0 && !look(du), "deleted");

    close(ta);
    int there = 1;
    for (int i = 0; i < 50 && there; i++) {
        there = look(v5);
        usleep(20000);
    }
    CHECK(!there, "ta0 gone: v5 with it");
    if (!bad)
        printf("vlantest: ok\n");
    return bad;
}

/* Rainyday: network namespaces with interfaces (ticket 0191). A veth pair
   made by netlink, one end moved into another namespace (ip link set v1
   netns N): seen there and no longer here, addresses on both carrying
   ping, UDP, TCP and IPv6 between the two. The same address in two
   namespaces, a route and ip_forward of one's own, a packet filter table
   of one's own. Two namespaces joined by a bridge in the first. A TUN made
   in a namespace is not seen outside. A name taken there: EEXIST. A
   namespace's end takes its veth and the other end with it, again and
   again (no interface left behind); one whose file is bound somewhere
   (ip netns add) lives until that is unmounted. Needs root. Prints "netnstest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_tun.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/veth.h>
#include <net/if.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("netnstest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int home;                        /* the namespace we came in */

static int new_ns(void)                 /* a new one, by descriptor; we stay at home */
{
    if (unshare(CLONE_NEWNET))
        return -1;
    int fd = open("/proc/self/ns/net", O_RDONLY | O_CLOEXEC);
    setns(home, CLONE_NEWNET);
    return fd;
}

static void in(int ns) { check("setns", setns(ns, CLONE_NEWNET) == 0); }

static int add(char *b, int at, int type, const void *data, int len)
{
    struct rtattr *a = (struct rtattr *)(b + at);
    a->rta_type = (unsigned short)type;
    a->rta_len = (unsigned short)RTA_LENGTH(len);
    if (len)
        memcpy(RTA_DATA(a), data, (size_t)len);
    return at + (int)RTA_ALIGN(a->rta_len);
}

/* sent in the namespace we are in; the ack's error */
static int ask(char *b, int len, int type, int flags)
{
    struct nlmsghdr *h = (void *)b;
    h->nlmsg_len = (unsigned)len;
    h->nlmsg_type = (unsigned short)type;
    h->nlmsg_flags = (unsigned short)(NLM_F_REQUEST | NLM_F_ACK | flags);
    int nl = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
    char r[2048] __attribute__((aligned(4)));
    struct nlmsghdr *rh = (void *)r;
    int e = -999;
    if (send(nl, b, (size_t)len, 0) == len && recv(nl, r, sizeof r, 0) >= (long)sizeof *rh && rh->nlmsg_type == NLMSG_ERROR)
        e = ((struct nlmsgerr *)NLMSG_DATA(rh))->error;
    close(nl);
    return e;
}

static char msg[1024] __attribute__((aligned(4)));

static int link_begin(const char *name, int up)
{
    memset(msg, 0, sizeof msg);
    struct ifinfomsg *i = NLMSG_DATA((struct nlmsghdr *)msg);
    i->ifi_change = up >= 0 ? IFF_UP : 0;
    i->ifi_flags = up > 0 ? IFF_UP : 0;
    return add(msg, NLMSG_LENGTH(sizeof *i), IFLA_IFNAME, name, (int)strlen(name) + 1);
}

/* ip link add NAME type veth peer name PEER [netns PEERNS] */
static int veth(const char *name, const char *peer, int peerns)
{
    int at = link_begin(name, -1), li = at, inf, pr;
    at = add(msg, at, IFLA_LINKINFO | NLA_F_NESTED, 0, 0);
    at = add(msg, at, IFLA_INFO_KIND, "veth", 4);
    inf = at;
    at = add(msg, at, IFLA_INFO_DATA | NLA_F_NESTED, 0, 0);
    pr = at;
    struct ifinfomsg none;
    memset(&none, 0, sizeof none);
    at = add(msg, at, VETH_INFO_PEER | NLA_F_NESTED, &none, sizeof none);
    at = add(msg, at, IFLA_IFNAME, peer, (int)strlen(peer) + 1);
    if (peerns >= 0)
        at = add(msg, at, IFLA_NET_NS_FD, &peerns, 4);
    ((struct rtattr *)(msg + pr))->rta_len = (unsigned short)(at - pr);
    ((struct rtattr *)(msg + inf))->rta_len = (unsigned short)(at - inf);
    ((struct rtattr *)(msg + li))->rta_len = (unsigned short)(at - li);
    return ask(msg, at, RTM_NEWLINK, NLM_F_CREATE | NLM_F_EXCL);
}

static int bridge(const char *name)
{
    int at = link_begin(name, -1), li = at;
    at = add(msg, at, IFLA_LINKINFO | NLA_F_NESTED, 0, 0);
    at = add(msg, at, IFLA_INFO_KIND, "bridge", 6);
    ((struct rtattr *)(msg + li))->rta_len = (unsigned short)(at - li);
    return ask(msg, at, RTM_NEWLINK, NLM_F_CREATE | NLM_F_EXCL);
}

static int up(const char *name) { return ask(msg, link_begin(name, 1), RTM_NEWLINK, 0); }
static int del(const char *name) { return ask(msg, link_begin(name, -1), RTM_DELLINK, 0); }

/* ip link add link LOWER name NAME type vlan id ID */
static int vlan(const char *name, const char *lower, uint16_t id)
{
    uint32_t under = if_nametoindex(lower);
    int at = add(msg, link_begin(name, -1), IFLA_LINK, &under, 4), li = at, inf;
    at = add(msg, at, IFLA_LINKINFO | NLA_F_NESTED, 0, 0);
    at = add(msg, at, IFLA_INFO_KIND, "vlan", 4);
    inf = at;
    at = add(msg, at, IFLA_INFO_DATA | NLA_F_NESTED, 0, 0);
    at = add(msg, at, IFLA_VLAN_ID, &id, 2);
    ((struct rtattr *)(msg + inf))->rta_len = (unsigned short)(at - inf);
    ((struct rtattr *)(msg + li))->rta_len = (unsigned short)(at - li);
    return ask(msg, at, RTM_NEWLINK, NLM_F_CREATE | NLM_F_EXCL);
}

/* the link's state, as RTM_GETLINK tells it (IFLA_OPERSTATE) and /sys, comes to be this (waited for: Linux's comes later) */
static int state(const char *name, int want, const char *word)
{
    for (int tries = 0; tries < 60; tries++, usleep(50000)) {
        int len = link_begin(name, -1), got = -1, sysok = 1;
        struct nlmsghdr *h = (void *)msg;
        h->nlmsg_len = (unsigned)len, h->nlmsg_type = RTM_GETLINK, h->nlmsg_flags = NLM_F_REQUEST;
        static char r[16384] __attribute__((aligned(4)));
        int nl = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
        long n = send(nl, msg, (size_t)len, 0) == len ? recv(nl, r, sizeof r, 0) : -1;
        close(nl);
        struct nlmsghdr *rh = (void *)r;
        if (n > 0 && rh->nlmsg_type == RTM_NEWLINK) {
            int left = (int)IFLA_PAYLOAD(rh);
            for (struct rtattr *a = IFLA_RTA(NLMSG_DATA(rh)); RTA_OK(a, left); a = RTA_NEXT(a, left))
                if (a->rta_type == IFLA_OPERSTATE)
                    got = *(uint8_t *)RTA_DATA(a);
        }
        char path[80], w[40] = "";
        snprintf(path, sizeof path, "/sys/class/net/%s/operstate", name);
        FILE *f = fopen(path, "r");
        if (f) {
            sysok = fscanf(f, "%39s", w) == 1 && !strcmp(w, word);
            fclose(f);
        }
        if (got == want && sysok)
            return 1;
        if (tries == 59)
            printf("netnstest: %s is %d, %s\n", name, got, w);
    }
    return 0;
}

static int down(const char *name) { return ask(msg, link_begin(name, 0), RTM_NEWLINK, 0); }

static int set_u32(const char *name, int attr, uint32_t v)
{
    int at = link_begin(name, -1);
    return ask(msg, add(msg, at, attr, &v, 4), RTM_NEWLINK, 0);
}

static int addr(const char *name, int fam, const char *a, int plen)
{
    uint8_t x[16];
    memset(msg, 0, sizeof msg);
    struct ifaddrmsg *m = NLMSG_DATA((struct nlmsghdr *)msg);
    m->ifa_family = (unsigned char)fam;
    m->ifa_prefixlen = (unsigned char)plen;
    m->ifa_flags = fam == AF_INET6 ? IFA_F_NODAD : 0;
    m->ifa_index = if_nametoindex(name);
    inet_pton(fam, a, x);
    int n = fam == AF_INET6 ? 16 : 4, at = NLMSG_LENGTH(sizeof *m);
    at = add(msg, at, IFA_LOCAL, x, n);
    at = add(msg, at, IFA_ADDRESS, x, n);
    return ask(msg, at, RTM_NEWADDR, NLM_F_CREATE | NLM_F_EXCL);
}

static int default_route(const char *gw, int type)
{
    uint32_t g = inet_addr(gw);
    memset(msg, 0, sizeof msg);
    struct rtmsg *m = NLMSG_DATA((struct nlmsghdr *)msg);
    m->rtm_family = AF_INET;
    m->rtm_table = RT_TABLE_MAIN;
    m->rtm_protocol = RTPROT_BOOT;
    m->rtm_scope = RT_SCOPE_UNIVERSE;
    m->rtm_type = RTN_UNICAST;
    return ask(msg, add(msg, NLMSG_LENGTH(sizeof *m), RTA_GATEWAY, &g, 4), type, type == RTM_NEWROUTE ? NLM_F_CREATE : 0);
}

static int readable(int fd, int ms)
{
    struct pollfd p = { fd, POLLIN, 0 };
    return poll(&p, 1, ms) == 1;
}

static socklen_t sa_of(struct sockaddr_storage *ss, int fam, const char *a, int port)
{
    memset(ss, 0, sizeof *ss);
    ss->ss_family = (sa_family_t)fam;
    if (fam == AF_INET6) {
        struct sockaddr_in6 *s = (void *)ss;
        s->sin6_port = htons((uint16_t)port);
        inet_pton(fam, a, &s->sin6_addr);
        return sizeof *s;
    }
    struct sockaddr_in *s = (void *)ss;
    s->sin_port = htons((uint16_t)port);
    inet_pton(fam, a, &s->sin_addr);
    return sizeof *s;
}

/* an echo request of n bytes answered, by a itself, its data back */
static int ping_n(const char *a, int n)
{
    static uint8_t p[65536], r[65536 + 64];
    int s = socket(AF_INET, SOCK_RAW | SOCK_CLOEXEC, IPPROTO_ICMP), ok = 0, room = 1 << 20;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, &room, sizeof room);
    memset(p, 0, 16);
    p[0] = 8, p[4] = 0x12, p[5] = 0x34, p[7] = 1;
    for (int i = 16; i < n; i++)
        p[i] = (uint8_t)(i * 7 + (i >> 8));
    uint32_t sum = 0;
    for (int i = 0; i < n; i += 2)
        sum += (uint32_t)(p[i] << 8 | (i + 1 < n ? p[i + 1] : 0));
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    sum = ~sum;
    p[2] = (uint8_t)(sum >> 8), p[3] = (uint8_t)sum;
    struct sockaddr_storage ss;
    socklen_t l = sa_of(&ss, AF_INET, a, 0);
    if (sendto(s, p, (size_t)n, 0, (void *)&ss, l) == n)
        while (!ok && readable(s, 1000)) {
            long k = recv(s, r, sizeof r, 0);
            ok = k == 20 + n && r[20] == 0 && r[24] == 0x12 && r[25] == 0x34 && memcmp(r + 28, p + 8, (size_t)n - 8) == 0 &&
                 memcmp(r + 12, &((struct sockaddr_in *)&ss)->sin_addr, 4) == 0;
        }
    close(s);
    return ok;
}

static int ping(const char *a) { return ping_n(a, 16) || ping_n(a, 16); }    /* (Linux loses one sent as the link comes up) */

/* type's traffic from namespace a to address in namespace b, and an answer */
static int talk(int a, int b, int fam, int type, const char *to, int port)
{
    struct sockaddr_storage ss, from;
    socklen_t l = sa_of(&ss, fam, to, port), fl = sizeof from;
    char buf[8] = "";
    int one = 1, ok = 0, c2 = -1;
    in(b);
    int srv = socket(fam, type | SOCK_CLOEXEC, 0);
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    int r = bind(srv, (void *)&ss, l);
    if (type == SOCK_STREAM)
        r |= listen(srv, 4);
    in(a);
    int c = socket(fam, type | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    int cr = connect(c, (void *)&ss, l);
    if (r || (cr && errno != EINPROGRESS))
        goto out;
    if (type == SOCK_STREAM) {
        struct pollfd p = { c, POLLOUT, 0 };
        if (!readable(srv, 2000) || (c2 = accept(srv, 0, 0)) < 0 || poll(&p, 1, 2000) != 1)
            goto out;
        ok = write(c, "hello", 5) == 5 && readable(c2, 2000) && read(c2, buf, sizeof buf) == 5 && !memcmp(buf, "hello", 5) &&
             write(c2, "you", 3) == 3 && readable(c, 2000) && read(c, buf, sizeof buf) == 3 && !memcmp(buf, "you", 3);
        /* more than the loop queue holds at once */
        static char big[65536], in_[65536];
        long sent = 0, had = 0;
        for (int i = 0; i < 65536; i++)
            big[i] = (char)(i * 7);
        while (ok && had < 65536) {
            long n = sent < 65536 ? write(c, big + sent, (size_t)(65536 - sent)) : 0;
            sent += n > 0 ? n : 0;
            if (!readable(c2, 2000) || (n = read(c2, in_ + had, (size_t)(65536 - had))) <= 0)
                break;
            had += n;
        }
        ok = ok && had == 65536 && !memcmp(big, in_, 65536);
    } else {
        ok = send(c, "hello", 5, 0) == 5 && readable(srv, 2000) && recvfrom(srv, buf, sizeof buf, 0, (void *)&from, &fl) == 5 &&
             sendto(srv, "you", 3, 0, (void *)&from, fl) == 3 && readable(c, 2000) && recv(c, buf, sizeof buf, 0) == 3;
    }
out:
    close(c);
    close(c2);
    close(srv);
    in(home);
    return ok;
}

static int proc_int(const char *path, int set)
{
    char b[8] = "";
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (set >= 0) {
        b[0] = (char)('0' + set), b[1] = '\n';
        if (write(fd, b, 2) != 2)
            b[0] = '?';
    } else if (pread(fd, b, 7, 0) < 1) {
        b[0] = '?';
    }
    close(fd);
    return b[0] - '0';
}

/* nftables: a table "netns" made (make), or how many tables there are (-1: no filter) */
static int nft(int make)
{
    struct { struct nlmsghdr h; uint8_t g[4]; } *m;
    int s = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_NETFILTER);
    static char b[8192] __attribute__((aligned(4)));
    int at = 0, n = 0;
    if (s < 0)
        return -1;
    memset(b, 0, sizeof b);
    for (int i = make ? 0 : 1; i < (make ? 3 : 2); i++) {
        int start = at;
        m = (void *)(b + at);
        m->h.nlmsg_type = i == 1 ? (10 << 8 | (make ? 0 : 1)) : i == 0 ? NLMSG_MIN_TYPE : NLMSG_MIN_TYPE + 1;
        m->h.nlmsg_flags = (unsigned short)(NLM_F_REQUEST | (i != 1 ? 0 : make ? NLM_F_CREATE | NLM_F_ACK : NLM_F_DUMP));
        m->g[0] = i == 1 ? 2 : 0;
        m->g[3] = i == 1 ? 0 : 10;      /* (res_id: the subsystem) */
        at += 20;
        if (i == 1 && make)
            at = add(b, at, 1, "netns", 6);
        m->h.nlmsg_len = (unsigned)(at - start);
    }
    send(s, b, (size_t)at, 0);
    while (readable(s, 500)) {
        long l = recv(s, b, sizeof b, 0);
        for (struct nlmsghdr *h = (void *)b; NLMSG_OK(h, l); h = NLMSG_NEXT(h, l)) {
            if (h->nlmsg_type == NLMSG_DONE || h->nlmsg_type == NLMSG_ERROR) {
                close(s);
                return h->nlmsg_type == NLMSG_DONE ? n : ((struct nlmsgerr *)NLMSG_DATA(h))->error;
            }
            n++;
        }
    }
    close(s);
    return -1;
}

static int gone(const char *name)       /* within 5 s (the namespace's end is a kernel thread's work) */
{
    for (int i = 0; i < 100 && if_nametoindex(name); i++)
        usleep(50000);
    return !if_nametoindex(name);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    home = open("/proc/self/ns/net", O_RDONLY | O_CLOEXEC);
    int a = new_ns(), b = new_ns();
    check("two namespaces", home >= 0 && a >= 0 && b >= 0);

    /* a pair's link: up with both ends up */
    check("a pair nw0, nw1", veth("nw0", "nw1", -1) == 0 && state("nw0", 2, "down") && state("nw1", 2, "down"));
    check("nw0 up alone: lowerlayerdown", up("nw0") == 0 && state("nw0", 3, "lowerlayerdown") && state("nw1", 2, "down"));
    check("a VLAN on it: the same", vlan("nw0.5", "nw0", 5) == 0 && up("nw0.5") == 0 && state("nw0.5", 3, "lowerlayerdown"));
    check("both up: up", up("nw1") == 0 && state("nw0", 6, "up") && state("nw1", 6, "up"));
    check("... and the VLAN", state("nw0.5", 6, "up"));
    check("nw1 down again: seen from nw0 and its VLAN", down("nw1") == 0 && state("nw1", 2, "down") &&
          state("nw0", 3, "lowerlayerdown") && state("nw0.5", 3, "lowerlayerdown"));
    check("ip link del nw0", del("nw0") == 0 && !if_nametoindex("nw1") && !if_nametoindex("nw0.5"));

    /* a pair, one end moved */
    check("ip link add nv0 type veth peer name nv1", veth("nv0", "nv1", -1) == 0);
    check("both here", if_nametoindex("nv0") && if_nametoindex("nv1"));
    check("again: EEXIST", veth("nv0", "nv2", -1) == -EEXIST && !if_nametoindex("nv2"));
    check("ip link set nv1 netns A", set_u32("nv1", IFLA_NET_NS_FD, (uint32_t)a) == 0);
    check("nv1 not here any more", !if_nametoindex("nv1"));
    in(a);
    check("nv1 there, nv0 not", if_nametoindex("nv1") && !if_nametoindex("nv0"));
    check("A: 10.91.0.2/24", addr("nv1", AF_INET, "10.91.0.2", 24) == 0 && up("nv1") == 0 && up("lo") == 0);
    check("A: fd91::2/64", addr("nv1", AF_INET6, "fd91::2", 64) == 0);
    in(home);
    check("home: 10.91.0.1/24", addr("nv0", AF_INET, "10.91.0.1", 24) == 0 && up("nv0") == 0);
    check("home: fd91::1/64", addr("nv0", AF_INET6, "fd91::1", 64) == 0);
    check("ping A from home", ping("10.91.0.2"));
    check("... of 4000 bytes: fragments", ping_n("10.91.0.2", 4000));
    check("... of 60000", ping_n("10.91.0.2", 60000));
    check("... of 4000 to ourselves", ping_n("10.91.0.1", 4000));
    in(a);
    check("A: a second address", addr("nv1", AF_INET, "10.91.0.5", 24) == 0);
    in(home);
    check("60000 bytes to an address not asked for yet: all wait for its MAC", ping_n("10.91.0.5", 60000));
    check("the one asked answers", ping("10.91.0.5") && ping("10.91.0.2"));
    in(a);
    check("ping home from A", ping("10.91.0.1"));
    in(home);
    check("UDP home to A", talk(home, a, AF_INET, SOCK_DGRAM, "10.91.0.2", 9100));
    check("TCP home to A", talk(home, a, AF_INET, SOCK_STREAM, "10.91.0.2", 9100));
    check("TCP A to home", talk(a, home, AF_INET, SOCK_STREAM, "10.91.0.1", 9100));
    check("UDP over IPv6", talk(home, a, AF_INET6, SOCK_DGRAM, "fd91::2", 9100));
    check("TCP over IPv6", talk(a, home, AF_INET6, SOCK_STREAM, "fd91::1", 9100));

    /* what is a namespace's own */
    in(b);
    check("B sees neither", !if_nametoindex("nv0") && !if_nametoindex("nv1"));
    check("B cannot reach A", !ping("10.91.0.2"));
    in(a);
    check("A: a default route", default_route("10.91.0.1", RTM_NEWROUTE) == 0);
    in(b);
    check("... not B's to delete", default_route("10.91.0.1", RTM_DELROUTE) == -ESRCH);
    int was = (in(home), proc_int("/proc/sys/net/ipv4/ip_forward", -1));
    in(b);
    check("B: ip_forward 0", proc_int("/proc/sys/net/ipv4/ip_forward", -1) == 0);
    check("B: ip_forward set", proc_int("/proc/sys/net/ipv4/ip_forward", 1) == 1);
    check("B: ip_forward 1", proc_int("/proc/sys/net/ipv4/ip_forward", -1) == 1);
    in(home);
    check("... home's as it was", proc_int("/proc/sys/net/ipv4/ip_forward", -1) == was);
    /* an interface's own settings, in its namespace alone */
    in(a);
    check("A: conf/nv1/rp_filter 2", proc_int("/proc/sys/net/ipv4/conf/nv1/rp_filter", 2) == 2 &&
          proc_int("/proc/sys/net/ipv4/conf/nv1/rp_filter", -1) == 2);
    check("A: conf/nv1/route_localnet, arp_notify", proc_int("/proc/sys/net/ipv4/conf/nv1/route_localnet", 1) == 1 &&
          proc_int("/proc/sys/net/ipv4/conf/nv1/arp_notify", 1) == 1);
    check("A: ipv6/conf/nv1/accept_ra 1, then 0", proc_int("/proc/sys/net/ipv6/conf/nv1/accept_ra", -1) == 1 &&
          proc_int("/proc/sys/net/ipv6/conf/nv1/accept_ra", 0) == 0 && proc_int("/proc/sys/net/ipv6/conf/nv1/accept_ra", -1) == 0);
    check("A: disable_ipv6 1: no address given", proc_int("/proc/sys/net/ipv6/conf/nv1/disable_ipv6", 1) == 1 &&
          proc_int("/proc/sys/net/ipv6/conf/nv1/disable_ipv6", -1) == 1);
    {
        char l[256];
        int seen = 0;
        FILE *f = fopen("/proc/net/if_inet6", "r");
        while (f && fgets(l, sizeof l, f))
            seen |= strstr(l, "nv1") != 0;
        if (f)
            fclose(f);
        check("A: no IPv6 address on it", !seen);
    }
    check("A: disable_ipv6 0", proc_int("/proc/sys/net/ipv6/conf/nv1/disable_ipv6", 0) == 0);
    check("A: accept_redirects 1 refused", proc_int("/proc/sys/net/ipv4/conf/nv1/accept_redirects", 1) == '?' - '0');
    in(b);
    check("B: ip_forward 1, IPv6 not disabled", proc_int("/proc/sys/net/ipv6/conf/all/disable_ipv6", -1) == 0);
    in(home);
    check("home: no conf/nv1", access("/proc/sys/net/ipv4/conf/nv1", F_OK) == -1 && access("/proc/sys/net/ipv4/conf/nv0/rp_filter", F_OK) == 0);
    int tables = nft(0);
    if (tables >= 0) {
        in(a);
        check("A: nft add table", nft(1) == 0 && nft(0) == 1);
        in(home);
        check("... none more at home", nft(0) == tables);
    }

    /* A and B joined by a bridge at home; B's end made there at once */
    check("bridge nbr", bridge("nbr") == 0 && up("nbr") == 0);
    uint32_t br = if_nametoindex("nbr");
    check("veth to A, to B", veth("nba", "eth0", a) == 0 && veth("nbb", "eth0", b) == 0);
    check("ports", set_u32("nba", IFLA_MASTER, br) == 0 && set_u32("nbb", IFLA_MASTER, br) == 0 && up("nba") == 0 && up("nbb") == 0);
    in(a);
    check("A's eth0", addr("eth0", AF_INET, "10.92.0.2", 24) == 0 && up("eth0") == 0);
    in(b);
    check("B's eth0", addr("eth0", AF_INET, "10.92.0.3", 24) == 0 && up("eth0") == 0);
    check("ping A from B", ping("10.92.0.2"));
    in(home);
    check("TCP B to A over the bridge", talk(b, a, AF_INET, SOCK_STREAM, "10.92.0.2", 9200));
    check("a name taken there: EEXIST", veth("nv1", "nv9", -1) == 0 && set_u32("nv1", IFLA_NET_NS_FD, (uint32_t)a) == -EEXIST);
    check("ip link del nv1: both ends", del("nv1") == 0 && !if_nametoindex("nv9"));

    /* a TUN of B's */
    in(b);
    int t = open("/dev/net/tun", O_RDWR | O_CLOEXEC);
    struct ifreq q;
    memset(&q, 0, sizeof q);
    strcpy(q.ifr_name, "ntun0");
    q.ifr_flags = IFF_TUN | IFF_NO_PI;
    check("B: a TUN", ioctl(t, TUNSETIFF, &q) == 0 && if_nametoindex("ntun0"));
    in(home);
    check("... not seen at home", !if_nametoindex("ntun0"));

    /* the ends */
    close(a);
    check("A ended: nv0 gone", gone("nv0"));
    check("... and nba", gone("nba"));
    close(b);
    usleep(300000);
    check("B held by its TUN's descriptor", if_nametoindex("nbb") != 0);
    close(t);
    check("... closed: nbb gone", gone("nbb"));
    check("ip link del nbr", del("nbr") == 0);
    for (int i = 0; i < 50 && !bad; i++) {
        int n = new_ns();
        check("again: a pair into a new namespace", veth("nl0", "nl1", n) == 0 && addr("nl0", AF_INET, "10.93.0.1", 24) == 0 && up("nl0") == 0);
        in(n);
        check("... its end", addr("nl1", AF_INET, "10.93.0.2", 24) == 0 && up("nl1") == 0 && ping("10.93.0.1"));
        in(home);
        close(n);
        check("... gone with it", gone("nl0"));
    }

    /* a connection its program closed, the other side not: it waits for that one's FIN, and holds nothing */
    {
        int n = new_ns(), one = 1;
        struct sockaddr_storage ss;
        socklen_t l = sa_of(&ss, AF_INET, "10.93.0.1", 9300);
        check("a pair, for a connection", veth("nl0", "nl1", n) == 0 && addr("nl0", AF_INET, "10.93.0.1", 24) == 0 && up("nl0") == 0);
        int srv = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        check("listen", bind(srv, (void *)&ss, l) == 0 && listen(srv, 1) == 0);
        in(n);
        check("its end", addr("nl1", AF_INET, "10.93.0.2", 24) == 0 && up("nl1") == 0);
        int c = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        check("connect", connect(c, (void *)&ss, l) == 0);
        in(home);
        int c2 = accept(srv, 0, 0);
        close(c);
        check("the FIN here", readable(c2, 1000));
        close(n);
        check("the namespace gone, its connection half closed", gone("nl0"));
        close(c2);
        close(srv);
    }

    /* ip netns add: the namespace held by its file, bound to another */
    const char *pin = "/tmp/netnstest.pin";
    close(open(pin, O_CREAT | O_WRONLY | O_CLOEXEC, 0));
    check("unshare", unshare(CLONE_NEWNET) == 0);
    check("bind /proc/thread-self/ns/net", mount("/proc/thread-self/ns/net", pin, "none", MS_BIND | MS_REC | MS_SHARED, 0) == 0);
    check("unlink of what is mounted on: EBUSY", unlink(pin) == -1 && errno == EBUSY);
    in(home);
    int p = open(pin, O_RDONLY | O_CLOEXEC);
    check("a pair into it", p >= 0 && veth("np0", "np1", p) == 0);
    close(p);
    usleep(300000);
    check("held by the mount alone", if_nametoindex("np0") != 0);
    p = open(pin, O_RDONLY | O_CLOEXEC);
    in(p);
    check("entered again: np1 there", if_nametoindex("np1") != 0);
    in(home);
    close(p);
    check("umount", umount2(pin, MNT_DETACH) == 0 && unlink(pin) == 0);
    check("... gone with it", gone("np0"));

    printf(bad ? "netnstest: FAILED\n" : "netnstest: ok\n");
    return bad;
}

/* Rainyday: socket options do what they say (ticket 0207): each read back;
   TTL, TOS, addresses and times of a datagram told to its receiver and set
   by its sender (IPv4, IPv6); SO_KEEPALIVE and TCP_USER_TIMEOUT end a dead
   connection, not a living one; SO_LINGER 0 resets, with a time close
   waits for the peer; TCP_INFO; SO_RCVLOWAT;
   MSG_WAITALL; multicast groups; SO_REUSEPORT shares; SO_BINDTODEVICE; what is not known is refused.
   It takes lo down for
   that (on Linux: in a namespace of its own; else not looked at). Prints "sockopttest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <net/route.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int bad;
#define CHECK(c, what) do { if (!(c)) { printf("sockopttest: FAIL %s (errno %d)\n", what, errno); fflush(stdout); bad = 1; } } while (0)

static int set(int s, int level, int opt, int v) { return setsockopt(s, level, opt, &v, sizeof v); }
static int get(int s, int level, int opt)
{
    int v = -77;
    socklen_t n = sizeof v;
    return getsockopt(s, level, opt, &v, &n) ? -errno - 1000 : v;
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static int lo(int up)
{
    int c = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq q;
    memset(&q, 0, sizeof q);
    strcpy(q.ifr_name, "lo");
    ioctl(c, SIOCGIFFLAGS, &q);
    q.ifr_flags = up ? q.ifr_flags | IFF_UP : q.ifr_flags & ~IFF_UP;
    int r = ioctl(c, SIOCSIFFLAGS, &q);
    close(c);
    return r;
}

/* Every other interface down (0), and up again those that were (1), the IPv4
   default route with them. On Rainyday only: a Linux's network is not ours. */
static void others(int up)
{
    static struct ifreq was[16];
    static int n;
    static struct rtentry gw;
    static char gwdev[IFNAMSIZ];
    struct utsname u;
    uname(&u);
    if (!strstr(u.version, "Rainyday") && !strstr(u.release, "rainyday"))
        return;
    int c = socket(AF_INET, SOCK_DGRAM, 0);
    if (!up) {
        n = 0, gwdev[0] = 0;
        char line[256], dev[IFNAMSIZ];
        unsigned dst, via, flags;
        FILE *f = fopen("/proc/net/route", "r");
        while (f && fgets(line, sizeof line, f))
            if (sscanf(line, "%15s %x %x %x", dev, &dst, &via, &flags) == 4 && !dst && (flags & RTF_GATEWAY) && !gwdev[0]) {
                struct sockaddr_in a = { .sin_family = AF_INET };
                memcpy(&gw.rt_dst, &a, sizeof a), memcpy(&gw.rt_genmask, &a, sizeof a);
                a.sin_addr.s_addr = via;
                memcpy(&gw.rt_gateway, &a, sizeof a);
                gw.rt_flags = RTF_UP | RTF_GATEWAY;
                strcpy(gwdev, dev), gw.rt_dev = gwdev;
            }
        if (f)
            fclose(f);
        struct if_nameindex *all = if_nameindex();
        for (struct if_nameindex *i = all; i && i->if_index && n < 16; i++) {
            struct ifreq *q = &was[n];
            memset(q, 0, sizeof *q);
            snprintf(q->ifr_name, sizeof q->ifr_name, "%s", i->if_name);
            if (!strcmp(q->ifr_name, "lo") || ioctl(c, SIOCGIFFLAGS, q) || !(q->ifr_flags & IFF_UP))
                continue;
            struct ifreq d = *q;
            d.ifr_flags &= ~IFF_UP;
            if (ioctl(c, SIOCSIFFLAGS, &d) == 0)
                n++;
        }
        if_freenameindex(all);
    } else {
        while (n > 0)
            ioctl(c, SIOCSIFFLAGS, &was[--n]);
        if (gwdev[0] && ioctl(c, SIOCADDRT, &gw) && errno != EEXIST)
            printf("sockopttest: the default route did not come back (errno %d)\n", errno), bad = 1;
    }
    close(c);
}

static struct sockaddr_in at(const char *ip, int port)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = inet_addr(ip) };
    return a;
}
static int port_of(int s)
{
    struct sockaddr_in a;
    socklen_t n = sizeof a;
    getsockname(s, (void *)&a, &n);
    return ntohs(a.sin_port);
}
static int bound(int type, const char *ip, int port, int shared)
{
    int s = socket(AF_INET, type, 0);
    if (shared)
        set(s, SOL_SOCKET, SO_REUSEPORT, 1);
    struct sockaddr_in a = at(ip, port);
    if (bind(s, (void *)&a, sizeof a) || (type == SOCK_STREAM && listen(s, 100))) {
        int e = errno;
        close(s);
        errno = e;
        return -1;
    }
    return s;
}
static void pair(int *c, int *s)
{
    int l = bound(SOCK_STREAM, "127.0.0.1", 0, 0);
    struct sockaddr_in a = at("127.0.0.1", port_of(l));
    *c = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(connect(*c, (void *)&a, sizeof a) == 0, "connect");
    *s = accept(l, 0, 0);
    close(l);
}
static int ready(int s, int ms) { struct pollfd p = { s, POLLIN, 0 }; return poll(&p, 1, ms); }

/* the control message level, type of m: its data */
static void *cm(struct msghdr *m, int level, int type)
{
    for (struct cmsghdr *c = CMSG_FIRSTHDR(m); c; c = CMSG_NXTHDR(m, c))
        if (c->cmsg_level == level && c->cmsg_type == type)
            return CMSG_DATA(c);
    return 0;
}
static char cbuf[512], data[64];
static struct iovec iov = { data, sizeof data };
static struct msghdr rx(int s)
{
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf, .msg_controllen = sizeof cbuf };
    memset(cbuf, 0, sizeof cbuf);
    if (!ready(s, 2000) || recvmsg(s, &m, 0) < 0)
        m.msg_controllen = 0;
    return m;
}
static struct cmsghdr *put(struct msghdr *m, int level, int type, const void *d, size_t n)
{
    struct cmsghdr *c = (void *)((char *)m->msg_control + m->msg_controllen);
    c->cmsg_level = level, c->cmsg_type = type, c->cmsg_len = CMSG_LEN(n);
    memcpy(CMSG_DATA(c), d, n);
    m->msg_controllen += CMSG_SPACE(n);
    return c;
}

static void numbers(void)
{
    static const struct { int type, level, opt, first, v; const char *name; } o[] = {
        { 1, SOL_SOCKET, SO_KEEPALIVE, 0, 1, "SO_KEEPALIVE" }, { 1, SOL_SOCKET, SO_REUSEPORT, 0, 1, "SO_REUSEPORT" },
        { 1, SOL_SOCKET, SO_RCVLOWAT, 1, 100, "SO_RCVLOWAT" }, { 1, SOL_SOCKET, SO_PRIORITY, 0, 3, "SO_PRIORITY" },
        { 1, IPPROTO_TCP, TCP_KEEPIDLE, 7200, 5, "TCP_KEEPIDLE" }, { 1, IPPROTO_TCP, TCP_KEEPINTVL, 75, 2, "TCP_KEEPINTVL" },
        { 1, IPPROTO_TCP, TCP_KEEPCNT, 9, 3, "TCP_KEEPCNT" }, { 1, IPPROTO_TCP, TCP_USER_TIMEOUT, 0, 4000, "TCP_USER_TIMEOUT" },
        { 1, IPPROTO_TCP, TCP_NODELAY, 0, 1, "TCP_NODELAY" }, { 1, IPPROTO_TCP, TCP_MAXSEG, 536, 1000, "TCP_MAXSEG" },
        { 2, IPPROTO_IP, IP_TTL, 64, 3, "IP_TTL" }, { 2, IPPROTO_IP, IP_TOS, 0, 16, "IP_TOS" },
        { 2, IPPROTO_IP, IP_PKTINFO, 0, 1, "IP_PKTINFO" }, { 2, IPPROTO_IP, IP_RECVTTL, 0, 1, "IP_RECVTTL" },
        { 2, IPPROTO_IP, IP_RECVTOS, 0, 1, "IP_RECVTOS" }, { 2, IPPROTO_IP, IP_FREEBIND, 0, 1, "IP_FREEBIND" },
    };
    int s[3] = { -1, socket(AF_INET, SOCK_STREAM, 0), socket(AF_INET, SOCK_DGRAM, 0) };
    for (unsigned i = 0; i < sizeof o / sizeof *o; i++) {
        int f = s[o[i].type];
        CHECK(get(f, o[i].level, o[i].opt) == o[i].first && set(f, o[i].level, o[i].opt, o[i].v) == 0 &&
              get(f, o[i].level, o[i].opt) == o[i].v, o[i].name);
    }
    CHECK(set(s[2], IPPROTO_IP, IP_TTL, 0) == -1 && errno == EINVAL, "a TTL of 0");
    CHECK(set(s[2], IPPROTO_IP, IP_TTL, 256) == -1 && errno == EINVAL, "a TTL of 256");
    CHECK(set(s[2], IPPROTO_IP, IP_TTL, -1) == 0 && get(s[2], IPPROTO_IP, IP_TTL) == 64, "a TTL of -1: the default");
    unsigned char ch = 9;
    CHECK(setsockopt(s[2], IPPROTO_IP, IP_TTL, &ch, 1) == 0 && get(s[2], IPPROTO_IP, IP_TTL) == 9, "a TTL as a char");
    CHECK(set(s[1], IPPROTO_TCP, TCP_KEEPIDLE, 0) == -1 && errno == EINVAL, "TCP_KEEPIDLE 0");
    CHECK(set(s[2], IPPROTO_TCP, TCP_NODELAY, 1) == -1 && (errno == ENOPROTOOPT || errno == EOPNOTSUPP), "TCP's on UDP");
    struct linger l = { 1, 7 };
    socklen_t n = sizeof l;
    CHECK(setsockopt(s[1], SOL_SOCKET, SO_LINGER, &l, sizeof l) == 0, "SO_LINGER");
    memset(&l, 0, sizeof l);
    CHECK(getsockopt(s[1], SOL_SOCKET, SO_LINGER, &l, &n) == 0 && l.l_onoff == 1 && l.l_linger == 7, "SO_LINGER read");
    for (int i = 1; i < 3; i++) {
        CHECK(set(s[i], SOL_SOCKET, 999, 1) == -1 && errno == ENOPROTOOPT, "an unknown SOL_SOCKET one set");
        CHECK(get(s[i], SOL_SOCKET, 999) == -ENOPROTOOPT - 1000, "an unknown SOL_SOCKET one read");
        CHECK(set(s[i], IPPROTO_IP, 999, 1) == -1 && errno == ENOPROTOOPT, "an unknown IPPROTO_IP one");
        CHECK(set(s[i], 777, 1, 1) == -1 && errno == ENOPROTOOPT, "an unknown level");
    }
    struct utsname u;
    uname(&u);
    if (strstr(u.version, "ainyday") || strstr(u.release, "ainyday")) {     /* (not here: said so) */
        CHECK(set(s[2], 17, 103, 1200) == -1 && errno == ENOPROTOOPT, "UDP_SEGMENT refused");
        CHECK(set(s[2], 17, 104, 1) == -1 && errno == ENOPROTOOPT, "UDP_GRO refused");
        CHECK(set(s[1], IPPROTO_TCP, TCP_FASTOPEN, 5) == -1 && errno == ENOPROTOOPT, "TCP_FASTOPEN refused");
        CHECK(set(s[1], SOL_SOCKET, 60, 1) == -1 && errno == ENOPROTOOPT, "SO_ZEROCOPY refused");
    } else {
        printf("sockopttest: another kernel: what Rainyday refuses not looked at\n");
    }
    int un = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(set(un, IPPROTO_TCP, TCP_NODELAY, 1) == -1 && errno == EOPNOTSUPP, "TCP_NODELAY on a UNIX socket");
    close(un), close(s[1]), close(s[2]);
}

static void told(void)
{
    int r = bound(SOCK_DGRAM, "0.0.0.0", 0, 0), c = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = at("127.0.0.3", port_of(r)), from;
    set(r, IPPROTO_IP, IP_PKTINFO, 1), set(r, IPPROTO_IP, IP_RECVTTL, 1), set(r, IPPROTO_IP, IP_RECVTOS, 1);
    set(r, SOL_SOCKET, SO_TIMESTAMP, 1);
    set(c, IPPROTO_IP, IP_TTL, 7), set(c, IPPROTO_IP, IP_TOS, 0x20);
    CHECK(sendto(c, "x", 1, 0, (void *)&a, sizeof a) == 1, "sendto");
    struct msghdr m = rx(r);
    struct in_pktinfo *p = cm(&m, IPPROTO_IP, IP_PKTINFO);
    int *ttl = cm(&m, IPPROTO_IP, IP_TTL);
    unsigned char *tos = cm(&m, IPPROTO_IP, IP_TOS);
    struct timeval *tv = cm(&m, SOL_SOCKET, SCM_TIMESTAMP);
    CHECK(p && p->ipi_ifindex == (int)if_nametoindex("lo") && p->ipi_addr.s_addr == inet_addr("127.0.0.3"), "IP_PKTINFO told");
    CHECK(ttl && *ttl == 7, "the TTL sent, told");
    CHECK(tos && *tos == 0x20, "the TOS sent, told");
    CHECK(tv && labs((long)(tv->tv_sec - time(0))) < 3, "SO_TIMESTAMP told");

    /* the sender's control messages */
    char cb[256];
    memset(cb, 0, sizeof cb);
    struct msghdr s = { .msg_name = &a, .msg_namelen = sizeof a, .msg_iov = &(struct iovec){ "yy", 2 }, .msg_iovlen = 1,
                        .msg_control = cb };
    struct in_pktinfo q = { .ipi_spec_dst.s_addr = inet_addr("127.0.0.7") };
    int t = 33;
    put(&s, IPPROTO_IP, IP_PKTINFO, &q, sizeof q);
    put(&s, IPPROTO_IP, IP_TTL, &t, sizeof t);
    CHECK(sendmsg(c, &s, 0) == 2, "sendmsg with IP_PKTINFO, IP_TTL");
    m = (struct msghdr){ .msg_name = &from, .msg_namelen = sizeof from, .msg_iov = &iov, .msg_iovlen = 1,
                         .msg_control = cbuf, .msg_controllen = sizeof cbuf };
    CHECK(ready(r, 2000) && recvmsg(r, &m, 0) == 2 && from.sin_addr.s_addr == q.ipi_spec_dst.s_addr, "from the address asked");
    ttl = cm(&m, IPPROTO_IP, IP_TTL);
    CHECK(ttl && *ttl == 33, "that datagram's own TTL");
    sendto(c, "x", 1, 0, (void *)&a, sizeof a);
    m = rx(r), ttl = cm(&m, IPPROTO_IP, IP_TTL);
    CHECK(ttl && *ttl == 7, "the next one's the socket's again");
    q.ipi_spec_dst.s_addr = inet_addr("203.0.113.1");
    s.msg_controllen = 0;
    put(&s, IPPROTO_IP, IP_PKTINFO, &q, sizeof q);
    CHECK(sendmsg(c, &s, 0) == -1 && errno == ENETUNREACH, "an address not ours");
    s.msg_controllen = 0;
    put(&s, IPPROTO_IP, 99, &t, sizeof t);
    CHECK(sendmsg(c, &s, 0) == -1 && errno == EINVAL, "an unknown control message: EINVAL");
    close(r), close(c);

    /* IPv6 */
    struct sockaddr_in6 b = { .sin6_family = AF_INET6, .sin6_addr = in6addr_any };
    socklen_t n = sizeof b;
    r = socket(AF_INET6, SOCK_DGRAM, 0), c = socket(AF_INET6, SOCK_DGRAM, 0);
    CHECK(bind(r, (void *)&b, sizeof b) == 0 && getsockname(r, (void *)&b, &n) == 0, "bind ::");
    CHECK(set(r, IPPROTO_IPV6, IPV6_RECVPKTINFO, 1) == 0 && set(r, IPPROTO_IPV6, IPV6_RECVHOPLIMIT, 1) == 0 &&
          set(r, IPPROTO_IPV6, IPV6_RECVTCLASS, 1) == 0, "IPv6's receive options");
    CHECK(set(c, IPPROTO_IPV6, IPV6_UNICAST_HOPS, 11) == 0 && get(c, IPPROTO_IPV6, IPV6_UNICAST_HOPS) == 11 &&
          set(c, IPPROTO_IPV6, IPV6_TCLASS, 0x48) == 0 && get(c, IPPROTO_IPV6, IPV6_TCLASS) == 0x48, "IPv6's send options");
    b.sin6_addr = in6addr_loopback;
    CHECK(sendto(c, "z", 1, 0, (void *)&b, sizeof b) == 1, "sendto ::1");
    m = rx(r);
    struct in6_pktinfo *p6 = cm(&m, IPPROTO_IPV6, IPV6_PKTINFO);
    int *hl = cm(&m, IPPROTO_IPV6, IPV6_HOPLIMIT), *tc = cm(&m, IPPROTO_IPV6, IPV6_TCLASS);
    CHECK(p6 && !memcmp(&p6->ipi6_addr, &in6addr_loopback, 16) && p6->ipi6_ifindex == if_nametoindex("lo"), "IPV6_PKTINFO told");
    CHECK(hl && *hl == 11, "the hop limit told");
    CHECK(tc && *tc == 0x48, "the traffic class told");
    s.msg_name = &b, s.msg_namelen = sizeof b, s.msg_controllen = 0;
    put(&s, IPPROTO_IPV6, IPV6_HOPLIMIT, &t, sizeof t);
    CHECK(sendmsg(c, &s, 0) == 2, "sendmsg with IPV6_HOPLIMIT");
    m = rx(r), hl = cm(&m, IPPROTO_IPV6, IPV6_HOPLIMIT);
    CHECK(hl && *hl == 33, "that datagram's own hop limit");
    close(r), close(c);

    int u[2];
    socketpair(AF_UNIX, SOCK_DGRAM, 0, u);
    set(u[1], SOL_SOCKET, SO_TIMESTAMP, 1);
    CHECK(write(u[0], "u", 1) == 1, "write");
    m = rx(u[1]), tv = cm(&m, SOL_SOCKET, SCM_TIMESTAMP);
    CHECK(tv && labs((long)(tv->tv_sec - time(0))) < 3, "SO_TIMESTAMP on a UNIX socket");
    close(u[0]), close(u[1]);
}

static void shares(void)
{
    for (int type = SOCK_STREAM; type <= SOCK_DGRAM; type++) {
        int a = bound(type, "127.0.0.1", 0, 1), port = port_of(a), got[2] = { 0, 0 };
        CHECK(bound(type, "127.0.0.1", port, 0) == -1 && errno == EADDRINUSE, "SO_REUSEPORT on one only");
        int b = bound(type, "127.0.0.1", port, 1), c[64];
        CHECK(b >= 0, "SO_REUSEPORT on both");
        struct sockaddr_in to = at("127.0.0.1", port);
        for (int i = 0; i < 64; i++) {
            c[i] = socket(AF_INET, type, 0);
            CHECK(connect(c[i], (void *)&to, sizeof to) == 0 && (type == SOCK_STREAM || send(c[i], "x", 1, 0) == 1), "connect");
        }
        for (int i = 0; i < 2; i++)
            while (ready(i ? b : a, 50) == 1) {
                got[i]++;
                if (type == SOCK_STREAM)
                    close(accept(i ? b : a, 0, 0));
                else if (recv(i ? b : a, data, 1, 0) != 1)
                    break;
            }
        CHECK(got[0] + got[1] == 64 && got[0] >= 8 && got[1] >= 8, "both sockets of the port get some");
        if (got[0] + got[1] != 64 || got[0] < 8 || got[1] < 8)
            printf("sockopttest: type %d: %d and %d\n", type, got[0], got[1]);
        for (int i = 0; i < 64; i++)
            close(c[i]);
        close(a), close(b);
    }
}

static void binds(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    char n[IFNAMSIZ] = "";
    socklen_t k = sizeof n;
    CHECK(setsockopt(s, SOL_SOCKET, SO_BINDTODEVICE, "nosuch", 7) == -1 && errno == ENODEV, "SO_BINDTODEVICE nosuch");
    CHECK(setsockopt(s, SOL_SOCKET, SO_BINDTODEVICE, "lo", 3) == 0 && getsockopt(s, SOL_SOCKET, SO_BINDTODEVICE, n, &k) == 0 &&
          !strcmp(n, "lo") && k == 3, "SO_BINDTODEVICE lo");
    struct sockaddr_in a = at("127.0.0.1", 0);
    CHECK(bind(s, (void *)&a, sizeof a) == 0, "bind");
    a.sin_port = htons(port_of(s));
    int c = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(sendto(c, "x", 1, 0, (void *)&a, sizeof a) == 1 && ready(s, 1000) == 1 && recv(s, data, 9, 0) == 1, "bound to lo: lo's come");
    close(s);
    if (if_nametoindex("eth0")) {
        s = socket(AF_INET, SOCK_DGRAM, 0);
        CHECK(setsockopt(s, SOL_SOCKET, SO_BINDTODEVICE, "eth0", 5) == 0, "SO_BINDTODEVICE eth0");
        a.sin_addr.s_addr = 0;
        CHECK(bind(s, (void *)&a, sizeof a) == 0, "bind");
        a.sin_addr.s_addr = inet_addr("127.0.0.1");
        sendto(c, "x", 1, 0, (void *)&a, sizeof a);
        CHECK(ready(s, 100) == 0, "bound to eth0: lo's do not come");
        close(s);
    }
    close(c);

    s = socket(AF_INET, SOCK_STREAM, 0);
    a = at("203.0.113.1", 0);
    CHECK(bind(s, (void *)&a, sizeof a) == -1 && errno == EADDRNOTAVAIL, "an address not ours");
    CHECK(set(s, IPPROTO_IP, IP_FREEBIND, 1) == 0 && bind(s, (void *)&a, sizeof a) == 0, "IP_FREEBIND");
    close(s);

    /* the address bound is the connection's; IP_BIND_ADDRESS_NO_PORT: its port later */
    int l = bound(SOCK_STREAM, "127.0.0.1", 0, 0);
    set(l, SOL_SOCKET, SO_KEEPALIVE, 1), set(l, IPPROTO_TCP, TCP_KEEPIDLE, 77);
    s = socket(AF_INET, SOCK_STREAM, 0);
    set(s, IPPROTO_IP, IP_BIND_ADDRESS_NO_PORT, 1);
    set(s, IPPROTO_TCP, TCP_MAXSEG, 600);
    a = at("127.0.0.9", 0);
    CHECK(bind(s, (void *)&a, sizeof a) == 0 && port_of(s) == 0, "bound without a port");
    a = at("127.0.0.1", port_of(l));
    CHECK(connect(s, (void *)&a, sizeof a) == 0 && port_of(s) != 0, "connect finds one");
    k = sizeof a;
    c = accept(l, (void *)&a, &k);
    CHECK(c >= 0 && a.sin_addr.s_addr == inet_addr("127.0.0.9"), "the peer sees the address bound");
    CHECK(get(c, SOL_SOCKET, SO_KEEPALIVE) == 1 && get(c, IPPROTO_TCP, TCP_KEEPIDLE) == 77, "accept's has the listener's options");
    int mss = get(s, IPPROTO_TCP, TCP_MAXSEG), mss2 = get(c, IPPROTO_TCP, TCP_MAXSEG);
    CHECK(mss >= 500 && mss <= 600 && mss2 >= 500 && mss2 <= 600, "TCP_MAXSEG: both ends'");
    close(l), close(s), close(c);
}

/* one sent to g by s: which of r's n sockets get it, as bits */
static int reach(int s, const char *g, int port, int *r, int n)
{
    struct sockaddr_in a = at(g, port);
    int bits = 0;
    if (sendto(s, "g", 1, 0, (void *)&a, sizeof a) != 1)
        return -1;
    for (int i = 0; i < n; i++)
        if (ready(r[i], 100) == 1 && recv(r[i], data, 9, 0) == 1)
            bits |= 1 << i;
    for (int i = 0; i < n; i++)
        if (ready(r[i], 0) == 1)
            bits |= 256;                /* (twice) */
    return bits;
}

static void groups(void)
{
    int r[2], s = socket(AF_INET, SOCK_DGRAM, 0), port = 0;
    for (int i = 0; i < 2; i++) {
        r[i] = socket(AF_INET, SOCK_DGRAM, 0);
        set(r[i], SOL_SOCKET, SO_REUSEADDR, 1);
        struct sockaddr_in a = at("0.0.0.0", port);
        CHECK(bind(r[i], (void *)&a, sizeof a) == 0, "two datagram sockets on a port by SO_REUSEADDR");
        port = port_of(r[i]);
    }
    CHECK(set(r[0], IPPROTO_IP, IP_MULTICAST_ALL, 0) == 0 && set(r[1], IPPROTO_IP, IP_MULTICAST_ALL, 0) == 0, "IP_MULTICAST_ALL");
    CHECK(get(s, IPPROTO_IP, IP_MULTICAST_TTL) == 1 && get(s, IPPROTO_IP, IP_MULTICAST_LOOP) == 1, "their defaults");
    struct in_addr i4 = { inet_addr("127.0.0.1") };
    CHECK(setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, &i4, sizeof i4) == 0, "IP_MULTICAST_IF");
    struct ip_mreq q = { { inet_addr("239.7.7.7") }, i4 }, w = { { inet_addr("10.7.7.7") }, i4 };
    CHECK(setsockopt(r[0], IPPROTO_IP, IP_ADD_MEMBERSHIP, &w, sizeof w) == -1 && errno == EINVAL, "no group: EINVAL");
    CHECK(setsockopt(r[0], IPPROTO_IP, IP_ADD_MEMBERSHIP, &q, sizeof q) == 0, "IP_ADD_MEMBERSHIP");
    CHECK(setsockopt(r[0], IPPROTO_IP, IP_ADD_MEMBERSHIP, &q, sizeof q) == -1 && errno == EADDRINUSE, "twice");
    CHECK(reach(s, "239.7.7.7", port, r, 2) == 1, "to the one that joined");
    CHECK(setsockopt(r[1], IPPROTO_IP, IP_ADD_MEMBERSHIP, &q, sizeof q) == 0, "the other too");
    CHECK(reach(s, "239.7.7.7", port, r, 2) == 3, "to both");
    CHECK(reach(s, "239.7.7.8", port, r, 2) == 0, "another group: to none");
    CHECK(setsockopt(r[0], IPPROTO_IP, IP_DROP_MEMBERSHIP, &q, sizeof q) == 0, "IP_DROP_MEMBERSHIP");
    CHECK(setsockopt(r[0], IPPROTO_IP, IP_DROP_MEMBERSHIP, &q, sizeof q) == -1 && errno == EADDRNOTAVAIL, "not in it");
    CHECK(reach(s, "239.7.7.7", port, r, 2) == 2, "to the one left");
    close(r[1]);
    CHECK(reach(s, "239.7.7.7", port, r, 1) == 0, "the last gone: to none");
    struct utsname u;                   /* (over a real interface: only where the network is a test's) */
    uname(&u);
    struct ip_mreqn e = { { inet_addr("239.7.7.7") }, { 0 }, (int)if_nametoindex("eth0") };
    if (e.imr_ifindex && (strstr(u.version, "ainyday") || strstr(u.release, "ainyday")) &&
        setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, &e, sizeof e) == 0 &&
        setsockopt(r[0], IPPROTO_IP, IP_ADD_MEMBERSHIP, &e, sizeof e) == 0) {
        int first = reach(s, "239.7.7.7", port, r, 1);
        if (first >= 0) {               /* (it has an address) */
            CHECK(first == 1, "by eth0: a copy to ourselves");
            set(s, IPPROTO_IP, IP_MULTICAST_LOOP, 0);
            CHECK(reach(s, "239.7.7.7", port, r, 1) == 0, "IP_MULTICAST_LOOP off: none");
            printf("sockopttest: multicast by eth0 looked at\n");
        }
    }
    close(r[0]), close(s);
}

static struct tcp_info info(int s, socklen_t *n)
{
    struct tcp_info i;
    memset(&i, 0, sizeof i);
    *n = sizeof i;
    if (getsockopt(s, IPPROTO_TCP, TCP_INFO, &i, n))
        *n = 0;
    return i;
}

/* a connection's numbers: libc's struct tcp_info ends at tcpi_total_retrans; what is after it by its place */
static void tells(void)
{
    int c, s;
    socklen_t n;
    pair(&c, &s);
    static char b[5000];
    for (int i = 0; i < 6; i++) {       /* (pauses between: not in the round trip) */
        CHECK(send(c, b, sizeof b, 0) == sizeof b && recv(s, b, sizeof b, MSG_WAITALL) == sizeof b, "5000 bytes");
        usleep(60000);
    }
    struct tcp_info i = info(c, &n);
    CHECK(n >= 104 && i.tcpi_state == TCP_ESTABLISHED, "TCP_INFO: established");
    CHECK(i.tcpi_rtt > 0 && i.tcpi_rtt < 30000, "its round trip without the program's pauses");
    CHECK(i.tcpi_rto >= 100000 && i.tcpi_rto <= 260000, "its timer near the least");
    CHECK(i.tcpi_unacked == 0 && i.tcpi_retransmits == 0 && i.tcpi_snd_mss >= 536 && i.tcpi_snd_cwnd >= 2, "nothing on its way");
    CHECK(i.tcpi_last_data_sent >= 40 && i.tcpi_last_data_sent < 5000, "last sent 60 ms ago");
    CHECK((i.tcpi_options & TCPI_OPT_WSCALE) && i.tcpi_snd_wscale > 0 && i.tcpi_rcv_wscale > 0, "window scales");
    if (i.tcpi_rtt >= 30000 || i.tcpi_rto > 260000)
        printf("sockopttest: rtt %u us, rto %u us\n", i.tcpi_rtt, i.tcpi_rto);
    union { char c[512]; uint64_t q[64]; uint32_t w[128]; } u;
    memset(&u, 0, sizeof u);
    n = sizeof u;
    CHECK(getsockopt(c, IPPROTO_TCP, TCP_INFO, &u, &n) == 0 && n >= 240, "240 bytes or more");
    CHECK(u.q[15] >= 30000 && u.q[15] <= 30001 && u.w[39] >= 6, "acknowledged: 30000 bytes (Linux: and the SYN), in 6 segments or more");
    memset(&u, 0, sizeof u);
    n = sizeof u;
    CHECK(getsockopt(s, IPPROTO_TCP, TCP_INFO, &u, &n) == 0 && u.q[16] == 30000 && u.w[38] >= 6, "received: 30000 bytes");
    memset(&u, 0x55, sizeof u);
    n = 10;
    CHECK(getsockopt(s, IPPROTO_TCP, TCP_INFO, &u, &n) == 0 && n == 10 && u.c[10] == 0x55, "asked for 10 bytes: 10");
    CHECK(set(s, IPPROTO_TCP, TCP_INFO, 1) == -1 && errno == ENOPROTOOPT, "TCP_INFO is not set");
    shutdown(s, SHUT_WR);
    CHECK(ready(c, 1000) == 1, "the peer's end");
    i = info(c, &n);
    CHECK(i.tcpi_state == TCP_CLOSE_WAIT, "TCP_INFO: close wait");
    close(c), close(s);
    int l = bound(SOCK_STREAM, "127.0.0.1", 0, 0), no = socket(AF_INET, SOCK_STREAM, 0), un = socket(AF_INET, SOCK_DGRAM, 0);
    i = info(l, &n);
    CHECK(i.tcpi_state == TCP_LISTEN && i.tcpi_unacked == 0 && i.tcpi_sacked == 100, "a listener's: its queue");
    i = info(no, &n);
    CHECK(n >= 104 && i.tcpi_state == TCP_CLOSE, "one not connected");
    CHECK(get(un, IPPROTO_TCP, TCP_INFO) == -EOPNOTSUPP - 1000 && get(no, 777, 1) == -EOPNOTSUPP - 1000, "a level it has not, read");
    close(l), close(no), close(un);
}

static void on_alarm(int n) { (void)n; }

/* fills c until nothing more goes: how much */
static long fill(int c)
{
    static char b[4096];
    long all = 0, k;
    for (int quiet = 0; quiet < 5;) {
        k = send(c, b, sizeof b, MSG_DONTWAIT);
        if (k > 0)
            all += k, quiet = 0;
        else
            quiet++, usleep(20000);
    }
    return all;
}

/* SO_LINGER with a time */
static void lingers(void)
{
    int c, s, w;
    struct linger one = { 1, 1 }, long_ = { 1, 20 };
    pair(&c, &s);
    setsockopt(c, SOL_SOCKET, SO_LINGER, &long_, sizeof long_);
    CHECK(send(c, "x", 1, 0) == 1, "send");
    double t = now();
    CHECK(close(c) == 0 && now() - t < 1, "SO_LINGER 20, all acknowledged: close is done at once");
    CHECK(recv(s, data, 9, 0) == 1 && recv(s, data, 9, 0) == 0, "and its peer has it all");
    close(s);

    pair(&c, &s);                       /* a peer that does not read: the whole time */
    setsockopt(c, SOL_SOCKET, SO_LINGER, &one, sizeof one);
    long all = fill(c), got = 0, k;
    static char b[65536];
    fcntl(c, F_SETFL, O_NONBLOCK);
    t = now();
    CHECK(close(c) == 0, "close");
    double d = now() - t;
    CHECK(d > 0.9 && d < 3, "SO_LINGER 1, a peer that does not read: 1 s (a nonblocking socket too)");
    while ((k = recv(s, b, sizeof b, 0)) > 0)
        got += k;
    CHECK(k == 0 && got == all, "what was left went after close");
    close(s);

    pair(&c, &s);                       /* a peer that reads later: until it has */
    setsockopt(c, SOL_SOCKET, SO_LINGER, &long_, sizeof long_);
    all = fill(c);
    pid_t p = fork();
    if (!p) {
        close(c);
        usleep(500000);
        for (got = 0; (k = recv(s, b, sizeof b, 0)) > 0;)
            got += k;
        _exit(k || got != all);
    }
    close(s);
    usleep(150000);                     /* (its copy of c is closed: ours is the last) */
    t = now();
    CHECK(dup2(1, c) == c, "dup2 over it");
    d = now() - t;
    CHECK(d > 0.2 && d < 10, "dup2 over it waits until the peer has read");
    if (d <= 0.2 || d >= 10)
        printf("sockopttest: dup2 took %.2f s, %ld bytes\n", d, all);
    close(c);
    CHECK(waitpid(p, &w, 0) == p && w == 0, "the peer read it all");

    pair(&c, &s);                       /* a signal ends the wait; so does no end of a process begin one */
    setsockopt(c, SOL_SOCKET, SO_LINGER, &long_, sizeof long_);
    fill(c);
    struct sigaction a = { .sa_handler = on_alarm, .sa_flags = SA_RESTART };
    sigaction(SIGALRM, &a, 0);
    p = fork();
    if (!p)
        _exit(0);                       /* (a copy closed: not the last, no wait) */
    CHECK(waitpid(p, &w, 0) == p, "a copy's end");
    struct itimerval it = { { 0, 0 }, { 0, 300000 } };
    setitimer(ITIMER_REAL, &it, 0);
    t = now();
    CHECK(close(c) == 0, "close with a signal: 0");
    d = now() - t;
    CHECK(d > 0.2 && d < 3, "a signal ends the wait");
    close(s);

    pair(&c, &s);
    setsockopt(c, SOL_SOCKET, SO_LINGER, &long_, sizeof long_);
    fill(c);
    t = now();
    p = fork();
    if (!p)
        for (;;)
            pause();
    close(c);                           /* (the child's is the last) */
    kill(p, SIGKILL);
    CHECK(waitpid(p, &w, 0) == p && now() - t < 3, "a process that ends does not wait");
    close(s);
}

static void ends(void)
{
    int c, s;
    pair(&c, &s);
    struct linger l = { 1, 0 };
    setsockopt(c, SOL_SOCKET, SO_LINGER, &l, sizeof l);
    close(c);
    CHECK(ready(s, 1000) == 1 && recv(s, data, 1, 0) == -1 && errno == ECONNRESET, "SO_LINGER 0: a reset");
    close(s);

    pair(&c, &s);
    set(s, SOL_SOCKET, SO_RCVLOWAT, 10);
    CHECK(send(c, "12345", 5, 0) == 5 && ready(s, 100) == 0, "SO_RCVLOWAT 10: 5 are not enough");
    CHECK(send(c, "67890", 5, 0) == 5 && ready(s, 1000) == 1 && recv(s, data, 20, 0) == 10, "10 are");
    CHECK(send(c, "123", 3, 0) == 3 && recv(s, data, 3, 0) == 3, "a call for 3: 3 are");
    close(c), close(s);

    /* MSG_WAITALL: what comes in pieces, whole; more than the stream has: what there is */
    static char big[150000], got[150000];
    for (int un = 0; un < 2; un++) {
        int p[2];
        if (un)
            socketpair(AF_UNIX, SOCK_STREAM, 0, p);
        else
            pair(&p[0], &p[1]);
        for (size_t i = 0; i < sizeof big; i++)
            big[i] = (char)(i * 7 >> 3);
        pid_t pid = fork();
        if (pid == 0) {
            close(p[1]);
            for (size_t at = 0; at < sizeof big; at += 30000) {
                for (size_t k = 0; k < 30000;)
                    k += (size_t)write(p[0], big + at + k, 30000 - k);
                usleep(20000);
            }
            write(p[0], "tail", 4);
            _exit(0);
        }
        close(p[0]);
        memset(got, 0, sizeof got);
        CHECK(recv(p[1], got, sizeof got, MSG_WAITALL) == (ssize_t)sizeof got && !memcmp(got, big, sizeof big), "MSG_WAITALL");
        CHECK(recv(p[1], got, 100, MSG_WAITALL) == 4, "MSG_WAITALL, the stream ended");
        close(p[1]);
        waitpid(pid, 0, 0);
    }

    /* keepalive, one end's; its peer answers: nothing happens. lo down: the
       peer is as dead. Another with data sent and TCP_USER_TIMEOUT */
    int c2, s2;
    pair(&c, &s), pair(&c2, &s2);
    set(c, SOL_SOCKET, SO_KEEPALIVE, 1);
    CHECK(!set(c, IPPROTO_TCP, TCP_KEEPIDLE, 1) && !set(c, IPPROTO_TCP, TCP_KEEPINTVL, 1) && !set(c, IPPROTO_TCP, TCP_KEEPCNT, 2), "keepalive's");
    CHECK(ready(c, 3600) == 0, "a living peer: the connection stays");
    set(c2, IPPROTO_TCP, TCP_USER_TIMEOUT, 1000);
    if (lo(0)) {
        printf("sockopttest: lo is not ours to take down: dead peers not looked at\n");
        return;
    }
    others(0);                          /* (nothing up at all: the timers stood still then) */
    double t = now();
    send(c2, "lost", 4, MSG_NOSIGNAL);
    CHECK(ready(c2, 8000) == 1, "TCP_USER_TIMEOUT: told");
    double d2 = now() - t;
    int e2 = get(c2, SOL_SOCKET, SO_ERROR);
    CHECK(d2 > 0.8 && d2 < 6 && (e2 == ETIMEDOUT || e2 == ENETUNREACH || e2 == EHOSTUNREACH), "TCP_USER_TIMEOUT of 1 s");
    CHECK(ready(c, 8000) == 1, "keepalive: told");
    double d = now() - t;
    int e = get(c, SOL_SOCKET, SO_ERROR);
    CHECK(d > 1.5 && d < 8 && (e == ETIMEDOUT || e == ENETUNREACH || e == EHOSTUNREACH), "keepalive: a dead peer");
    if (bad)
        printf("sockopttest: user timeout %.1f s, error %d; keepalive %.1f s, error %d\n", d2, e2, d, e);
    lo(1);
    close(c), close(s), close(c2), close(s2);

    /* lo alone up: a closed connection goes from TIME_WAIT (Rainyday: after 2 s) */
    pair(&c, &s);
    int port = port_of(c), left = 1;
    close(c), usleep(50000), close(s);
    struct utsname u;
    uname(&u);
    if (strstr(u.version, "Rainyday") || strstr(u.release, "rainyday")) {
        for (int i = 0; i < 100 && left; i++) {
            char line[256];
            unsigned p, st;
            usleep(100000), left = 0;
            FILE *f = fopen("/proc/net/tcp", "r");
            while (f && fgets(line, sizeof line, f))
                left |= sscanf(line, " %*d: %*8x:%x %*8x:%*x %x", &p, &st) == 2 && (int)p == port;
            if (f)
                fclose(f);
        }
        CHECK(!left, "TIME_WAIT over, lo alone up");
    }
    others(1);
}

/* a dump of type, its header h: how many messages, those whose 32-bit word
   (or byte) at off is not want counted by 1000; or the error */
static int dump(int s, int type, const void *h, size_t n, size_t off, size_t size, unsigned want)
{
    struct { struct nlmsghdr n; char b[64]; } q;
    static char b[32768];
    memset(&q, 0, sizeof q);
    q.n.nlmsg_len = NLMSG_LENGTH(n), q.n.nlmsg_type = type, q.n.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
    memcpy(NLMSG_DATA(&q.n), h, n);
    int count = 0;
    if (send(s, &q, q.n.nlmsg_len, 0) < 0)
        return -errno;
    for (;;) {
        int r = (int)recv(s, b, sizeof b, 0);
        if (r <= 0)
            return -errno;
        for (struct nlmsghdr *m = (void *)b; NLMSG_OK(m, r); m = NLMSG_NEXT(m, r)) {
            if (m->nlmsg_type == NLMSG_DONE)
                return *(int *)NLMSG_DATA(m) < 0 ? *(int *)NLMSG_DATA(m) : count;
            if (m->nlmsg_type == NLMSG_ERROR)
                return *(int *)NLMSG_DATA(m);
            unsigned v = 0;
            memcpy(&v, (char *)NLMSG_DATA(m) + off, size);  /* (a byte: little endian or not, below) */
            if (size == 1)
                v = *((unsigned char *)NLMSG_DATA(m) + off);
            count += v == want ? 1 : 1000;
        }
    }
}

/* NETLINK_GET_STRICT_CHK: the kernel filters a dump (podman's netavark needs it) */
static void strict(void)
{
    int s = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    struct timeval t = { 5, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
    unsigned lo = if_nametoindex("lo");
    struct ifaddrmsg a = { .ifa_family = AF_INET, .ifa_index = lo };
    struct rtmsg r = { .rtm_family = AF_INET, .rtm_table = RT_TABLE_MAIN };
    CHECK(set(s, SOL_NETLINK, NETLINK_GET_STRICT_CHK, 1) == 0 && get(s, SOL_NETLINK, NETLINK_GET_STRICT_CHK) == 1, "NETLINK_GET_STRICT_CHK");
    int n = dump(s, RTM_GETADDR, &a, sizeof a, offsetof(struct ifaddrmsg, ifa_index), 4, lo);
    CHECK(n >= 1 && n < 1000, "lo's addresses alone");
    CHECK(dump(s, RTM_GETROUTE, &r, sizeof r, offsetof(struct rtmsg, rtm_table), 1, RT_TABLE_MAIN) < 1000, "the main table's routes alone");
    r.rtm_protocol = 77;
    n = dump(s, RTM_GETROUTE, &r, sizeof r, 0, 1, AF_INET);
    CHECK(n == 0 || n == -ENOENT, "a protocol's routes: none");
    a.ifa_prefixlen = 8;
    CHECK(dump(s, RTM_GETADDR, &a, sizeof a, 0, 1, 0) == -EINVAL, "a prefix length to filter by: EINVAL");
    set(s, SOL_NETLINK, NETLINK_GET_STRICT_CHK, 0);
    CHECK(dump(s, RTM_GETADDR, &a, sizeof a, 0, 1, AF_INET) >= 1, "not strict: not looked at");
    close(s);
}

/* the same through socketcall, its arguments in memory: the types, flags and
   options there are the arch's own too (mips's were taken as everybody's) */
static void bycall(void)
{
#ifdef SYS_socketcall
    long a[5] = { AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0 };
    int t = 0;
    socklen_t k = sizeof t;
    int s = (int)syscall(SYS_socketcall, 1, a);
    CHECK(s >= 0 && getsockopt(s, SOL_SOCKET, SO_TYPE, &t, &k) == 0 && t == SOCK_DGRAM, "socketcall: a datagram socket");
    CHECK((fcntl(s, F_GETFL) & O_NONBLOCK) && fcntl(s, F_GETFD) == FD_CLOEXEC, "socketcall: its flags");
    t = 0, k = sizeof t;
    long o[5] = { s, SOL_SOCKET, SO_TYPE, (long)&t, (long)&k };
    CHECK(syscall(SYS_socketcall, 15, o) == 0 && t == SOCK_DGRAM, "socketcall: getsockopt");
    close(s);
    struct sockaddr_un u = { .sun_family = AF_UNIX };   /* (a name of the kernel's choosing) */
    k = sizeof u;
    s = socket(AF_UNIX, SOCK_STREAM, 0);
    int c = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(bind(s, (struct sockaddr *)&u, 2) == 0 && listen(s, 1) == 0 && getsockname(s, (struct sockaddr *)&u, &k) == 0 &&
          connect(c, (struct sockaddr *)&u, k) == 0, "a connection");
    long p[5] = { s, 0, 0, SOCK_NONBLOCK | SOCK_CLOEXEC };
    int f = (int)syscall(SYS_socketcall, 18, p);
    CHECK(f >= 0 && (fcntl(f, F_GETFL) & O_NONBLOCK) && fcntl(f, F_GETFD) == FD_CLOEXEC, "socketcall: accept4's flags");
    close(f);
    close(c);
    close(s);
#endif
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    bycall();
    alarm(60);
    lo(1);
    numbers();
    told();
    shares();
    binds();
    groups();
    strict();
    ends();
    tells();
    lingers();
    if (!bad)
        printf("sockopttest: ok\n");
    return bad;
}

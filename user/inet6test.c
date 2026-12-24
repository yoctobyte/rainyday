/* Rainyday: AF_INET6 sockets with IPv4 inside. There is no IPv6 here, so
   this is Linux's dual stack without an IPv6 address. A server on [::]
   (Python's http.server, nginx's "listen [::]:80") takes IPv4 clients,
   named ::ffff:a.b.c.d. IPV6_V6ONLY binds and listens beside an IPv4
   socket on the same port, and hears nothing. ::1 and other IPv6
   addresses are EADDRNOTAVAIL to bind and ENETUNREACH to reach. UDP the
   same. Prints "inet6test: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int bad;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("inet6test: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

static int mapped(const struct sockaddr_in6 *a, const char *v4)
{
    char b[64];
    char want[64];
    snprintf(want, sizeof want, "::ffff:%s", v4);
    return a->sin6_family == AF_INET6 && inet_ntop(AF_INET6, &a->sin6_addr, b, sizeof b) && !strcmp(b, want);
}

int main(void)
{
    struct ifreq ifr = { .ifr_name = "lo" };
    int c0 = socket(AF_INET, SOCK_DGRAM, 0);
    if (c0 >= 0 && ioctl(c0, SIOCGIFFLAGS, &ifr) == 0 && !(ifr.ifr_flags & IFF_UP)) {
        ifr.ifr_flags |= IFF_UP;
        ioctl(c0, SIOCSIFFLAGS, &ifr);
    }

    /* a dual-stack listener on [::]:port, an IPv4 client */
    int l = socket(AF_INET6, SOCK_STREAM, 0), one = 1, off = 0;
    CHECK(l >= 0, "an AF_INET6 stream socket");
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    int v = -1;
    socklen_t vl = sizeof v;
    CHECK(getsockopt(l, IPPROTO_IPV6, IPV6_V6ONLY, &v, &vl) == 0 && v == 0, "IPV6_V6ONLY off at first");
    struct sockaddr_in6 a = { .sin6_family = AF_INET6, .sin6_addr = IN6ADDR_ANY_INIT };
    socklen_t al = sizeof a;
    CHECK(bind(l, (void *)&a, sizeof a) == 0 && listen(l, 4) == 0 && getsockname(l, (void *)&a, &al) == 0 &&
          al == sizeof a && a.sin6_family == AF_INET6 && a.sin6_port, "bind [::] and listen");
    int port = ntohs(a.sin6_port);
    int c = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    CHECK(connect(c, (void *)&to, sizeof to) == 0, "an IPv4 client to [::]");
    struct sockaddr_in6 peer;
    socklen_t pl = sizeof peer;
    int s = accept(l, (void *)&peer, &pl);
    CHECK(s >= 0 && pl == sizeof peer && mapped(&peer, "127.0.0.1"), "accepted, named ::ffff:127.0.0.1");
    CHECK(write(c, "hi", 2) == 2, "write");
    char buf[4] = { 0 };
    CHECK(read(s, buf, 2) == 2 && !memcmp(buf, "hi", 2), "the data");
    struct sockaddr_in6 me;
    socklen_t ml = sizeof me;
    CHECK(getsockname(s, (void *)&me, &ml) == 0 && mapped(&me, "127.0.0.1"), "its own name");
    int d = 0;
    socklen_t dl = sizeof d;
    CHECK(getsockopt(s, SOL_SOCKET, SO_DOMAIN, &d, &dl) == 0 && d == AF_INET6, "SO_DOMAIN");

    /* an AF_INET6 client to ::ffff:127.0.0.1 */
    int c6 = socket(AF_INET6, SOCK_STREAM, 0);
    struct sockaddr_in6 t6 = { .sin6_family = AF_INET6, .sin6_port = htons(port) };
    inet_pton(AF_INET6, "::ffff:127.0.0.1", &t6.sin6_addr);
    CHECK(connect(c6, (void *)&t6, sizeof t6) == 0, "an AF_INET6 client to ::ffff:127.0.0.1");
    int s2 = accept(l, 0, 0);
    CHECK(s2 >= 0, "accepted it");

    /* IPV6_V6ONLY beside an IPv4 listener on one port: both bind, the IPv4 one hears */
    int l4 = socket(AF_INET, SOCK_STREAM, 0), l6 = socket(AF_INET6, SOCK_STREAM | SOCK_NONBLOCK, 0);
    struct sockaddr_in b4 = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_ANY) };
    socklen_t b4l = sizeof b4;
    CHECK(bind(l4, (void *)&b4, sizeof b4) == 0 && listen(l4, 4) == 0 && getsockname(l4, (void *)&b4, &b4l) == 0, "an IPv4 listener");
    CHECK(setsockopt(l6, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one) == 0, "IPV6_V6ONLY");
    struct sockaddr_in6 b6 = { .sin6_family = AF_INET6, .sin6_port = b4.sin_port, .sin6_addr = IN6ADDR_ANY_INIT };
    CHECK(bind(l6, (void *)&b6, sizeof b6) == 0 && listen(l6, 4) == 0, "[::] V6ONLY on the IPv4 listener's port");
    int c3 = socket(AF_INET, SOCK_STREAM, 0);
    to.sin_port = b4.sin_port;
    CHECK(connect(c3, (void *)&to, sizeof to) == 0 && accept(l4, 0, 0) >= 0, "the IPv4 listener hears");
    CHECK(accept(l6, 0, 0) == -1 && errno == EAGAIN, "the V6ONLY one hears no IPv4");
    struct pollfd pf = { l6, POLLIN, 0 };
    CHECK(poll(&pf, 1, 50) == 0, "nor polls readable");
    CHECK(setsockopt(l6, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off) == -1, "IPV6_V6ONLY after bind");

    /* IPv6 for real (0165): TCP over ::1, names */
    int x = socket(AF_INET6, SOCK_STREAM, 0);
    struct sockaddr_in6 lo6 = { .sin6_family = AF_INET6, .sin6_addr = IN6ADDR_LOOPBACK_INIT };
    socklen_t lo6l = sizeof lo6;
    CHECK(bind(x, (void *)&lo6, sizeof lo6) == 0 && listen(x, 4) == 0 && getsockname(x, (void *)&lo6, &lo6l) == 0,
          "bind ::1, listen");
    int y = socket(AF_INET6, SOCK_STREAM, 0);
    CHECK(connect(y, (void *)&lo6, sizeof lo6) == 0, "connect to [::1]");
    struct sockaddr_in6 pa;
    socklen_t pal = sizeof pa;
    int z = accept(x, (void *)&pa, &pal);
    CHECK(z >= 0 && pa.sin6_family == AF_INET6 && IN6_IS_ADDR_LOOPBACK(&pa.sin6_addr), "accepted, from ::1");
    CHECK(write(y, "v6", 2) == 2 && read(z, buf, 2) == 2 && !memcmp(buf, "v6", 2), "data over IPv6");
    struct sockaddr_in6 yn;
    socklen_t ynl = sizeof yn;
    CHECK(getsockname(y, (void *)&yn, &ynl) == 0 && IN6_IS_ADDR_LOOPBACK(&yn.sin6_addr) && yn.sin6_port == pa.sin6_port,
          "the client's own name ::1");
    struct sockaddr_in to4 = { .sin_family = AF_INET, .sin_port = lo6.sin6_port, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int w = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(connect(w, (void *)&to4, sizeof to4) == -1 && errno == ECONNREFUSED, "a ::1 listener takes no IPv4");
    struct sockaddr_in6 g6 = { .sin6_family = AF_INET6, .sin6_port = htons(80) };
    inet_pton(AF_INET6, "fe80::1", &g6.sin6_addr);
    int x2 = socket(AF_INET6, SOCK_STREAM, 0);
    CHECK(connect(x2, (void *)&g6, sizeof g6) == -1 && errno == EINVAL, "fe80::1 without its interface: EINVAL");
    close(w), close(x2), close(y), close(z), close(x);

    /* UDP on [::] */
    int u = socket(AF_INET6, SOCK_DGRAM, 0), u4 = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in6 ua = { .sin6_family = AF_INET6, .sin6_addr = IN6ADDR_ANY_INIT };
    socklen_t ual = sizeof ua;
    CHECK(bind(u, (void *)&ua, sizeof ua) == 0 && getsockname(u, (void *)&ua, &ual) == 0, "UDP [::]");
    to.sin_port = ua.sin6_port;
    CHECK(sendto(u4, "dg", 2, 0, (void *)&to, sizeof to) == 2, "an IPv4 datagram to it");
    struct sockaddr_in6 from;
    socklen_t fl = sizeof from;
    char g[4] = { 0 };
    CHECK(recvfrom(u, g, sizeof g, 0, (void *)&from, &fl) == 2 && fl == sizeof from && mapped(&from, "127.0.0.1"),
          "received, from ::ffff:127.0.0.1");
    CHECK(sendto(u, "dg", 2, 0, (void *)&g6, sizeof g6) == -1 && errno == EINVAL, "UDP to fe80::1 without its interface");
    struct sockaddr_in6 u6 = { .sin6_family = AF_INET6, .sin6_port = ua.sin6_port, .sin6_addr = IN6ADDR_LOOPBACK_INIT };
    int u2 = socket(AF_INET6, SOCK_DGRAM, 0);
    CHECK(sendto(u2, "d6", 2, 0, (void *)&u6, sizeof u6) == 2, "a datagram to [::1]");
    fl = sizeof from;
    CHECK(recvfrom(u, g, sizeof g, 0, (void *)&from, &fl) == 2 && !memcmp(g, "d6", 2) && fl == sizeof from &&
          IN6_IS_ADDR_LOOPBACK(&from.sin6_addr), "received, from ::1");
    /* a ping socket: an echo to ::1 and its reply */
    int pg = socket(AF_INET6, SOCK_DGRAM, IPPROTO_ICMPV6);
    unsigned char echo[16] = { 128, 0, 0, 0, 0, 0, 0, 7, 'p', 'i', 'n', 'g' }, rep[64];
    struct sockaddr_in6 pt = { .sin6_family = AF_INET6, .sin6_addr = IN6ADDR_LOOPBACK_INIT };
    CHECK(pg >= 0 && sendto(pg, echo, sizeof echo, 0, (void *)&pt, sizeof pt) == sizeof echo, "ICMPv6 echo to ::1");
    struct pollfd pp = { pg, POLLIN, 0 };
    CHECK(poll(&pp, 1, 1000) == 1 && recv(pg, rep, sizeof rep, 0) == sizeof echo && rep[0] == 129 && rep[7] == 7 &&
          !memcmp(rep + 8, "ping", 4), "its reply");
    close(pg), close(u2);
    /* a closed port on ::1: ICMPv6 port unreachable, ECONNREFUSED on the connected socket */
    int uc = socket(AF_INET6, SOCK_DGRAM, 0);
    struct sockaddr_in6 cl = { .sin6_family = AF_INET6, .sin6_port = htons(9), .sin6_addr = IN6ADDR_LOOPBACK_INIT };
    CHECK(connect(uc, (void *)&cl, sizeof cl) == 0 && send(uc, "x", 1, 0) == 1, "UDP to a closed [::1] port");
    struct pollfd pe = { uc, POLLIN, 0 };
    poll(&pe, 1, 500);
    CHECK(recv(uc, g, sizeof g, MSG_DONTWAIT) == -1 && errno == ECONNREFUSED, "ECONNREFUSED (ICMPv6 port unreachable)");
    close(uc);
    /* multicast: a socket joins ff02::fb (any interface); another sends to it: the copy comes back to the member */
    int mr = socket(AF_INET6, SOCK_DGRAM, 0), ms = socket(AF_INET6, SOCK_DGRAM, 0);
    struct sockaddr_in6 mb = { .sin6_family = AF_INET6, .sin6_port = htons(5353), .sin6_addr = IN6ADDR_ANY_INIT };
    struct ipv6_mreq mq = { .ipv6mr_interface = 0 };
    inet_pton(AF_INET6, "ff02::fb", &mq.ipv6mr_multiaddr);
    CHECK(setsockopt(mr, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) == 0 && bind(mr, (void *)&mb, sizeof mb) == 0 &&
          setsockopt(mr, IPPROTO_IPV6, IPV6_JOIN_GROUP, &mq, sizeof mq) == 0, "join ff02::fb");
    struct sockaddr_in6 mt = mb;
    mt.sin6_addr = mq.ipv6mr_multiaddr;
    int ms_ok = 0;
    for (int i = 0; i < 30 && !ms_ok; i++)     /* (the link-local source: usable once its DAD second is over) */
        if (!(ms_ok = sendto(ms, "md", 2, 0, (void *)&mt, sizeof mt) == 2))
            usleep(100000);
    CHECK(ms_ok, "to ff02::fb");
    struct pollfd pm = { mr, POLLIN, 0 };
    CHECK(poll(&pm, 1, 1000) == 1 && recv(mr, g, sizeof g, 0) == 2 && !memcmp(g, "md", 2), "the member has it");
    CHECK(setsockopt(mr, IPPROTO_IPV6, IPV6_LEAVE_GROUP, &mq, sizeof mq) == 0, "leave");
    CHECK(sendto(ms, "m2", 2, 0, (void *)&mt, sizeof mt) == 2 && poll(&pm, 1, 300) == 0, "not after leaving");
    close(mr), close(ms);
    /* raw IPv6, another protocol (253, for experiments): its bytes over ::1, no header; IPV6_CHECKSUM at 2 */
    int r1 = socket(AF_INET6, SOCK_RAW, 253), r2 = socket(AF_INET6, SOCK_RAW, 253);
    int coff = 2;
    CHECK(r1 >= 0 && r2 >= 0 && setsockopt(r1, IPPROTO_IPV6, IPV6_CHECKSUM, &coff, sizeof coff) == 0 &&
          setsockopt(r2, IPPROTO_IPV6, IPV6_CHECKSUM, &coff, sizeof coff) == 0, "raw IPv6 sockets, IPV6_CHECKSUM");
    struct sockaddr_in6 rt = { .sin6_family = AF_INET6, .sin6_addr = IN6ADDR_LOOPBACK_INIT };
    unsigned char rb[8] = { 'r', 'w', 0, 0, 'a', 'b', 'c', 'd' }, rr[16];
    CHECK(sendto(r1, rb, sizeof rb, 0, (void *)&rt, sizeof rt) == sizeof rb, "a raw send to ::1");
    struct pollfd pr = { r2, POLLIN, 0 };
    CHECK(poll(&pr, 1, 1000) == 1 && recv(r2, rr, sizeof rr, 0) == sizeof rb && rr[0] == 'r' && !memcmp(rr + 4, "abcd", 4) &&
          (rr[2] | rr[3]), "received, the payload alone, its checksum filled");
    close(r1), close(r2);
    /* big datagrams over lo (64 KiB, as Linux's lo: not fragmented, not dropped) */
    {
        static char bg[60000], bk[60000];
        for (size_t i = 0; i < sizeof bg; i++)
            bg[i] = (char)(i * 13);
        int b1 = socket(AF_INET6, SOCK_DGRAM, 0), b2 = socket(AF_INET6, SOCK_DGRAM, 0);
        struct sockaddr_in6 bb = { .sin6_family = AF_INET6, .sin6_port = htons(7602), .sin6_addr = IN6ADDR_LOOPBACK_INIT };
        CHECK(bind(b2, (void *)&bb, sizeof bb) == 0 && sendto(b1, bg, sizeof bg, 0, (void *)&bb, sizeof bb) == sizeof bg,
              "60000 bytes to [::1]");
        struct pollfd pb = { b2, POLLIN, 0 };
        CHECK(poll(&pb, 1, 1000) == 1 && recv(b2, bk, sizeof bk, 0) == sizeof bg && !memcmp(bg, bk, sizeof bg),
              "60000 bytes back");
        close(b1), close(b2);
        int c1 = socket(AF_INET, SOCK_DGRAM, 0), c2 = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in cb = { .sin_family = AF_INET, .sin_port = htons(7603), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
        CHECK(bind(c2, (void *)&cb, sizeof cb) == 0 && sendto(c1, bg, 9000, 0, (void *)&cb, sizeof cb) == 9000, "9000 bytes to 127.0.0.1");
        pb.fd = c2;
        CHECK(poll(&pb, 1, 1000) == 1 && recv(c2, bk, sizeof bk, 0) == 9000 && !memcmp(bg, bk, 9000), "9000 bytes back");
        close(c1), close(c2);
    }
    char dv[8] = { 0 };
    int df = open("/proc/sys/net/ipv6/conf/all/disable_ipv6", O_RDONLY);
    CHECK(df >= 0 && read(df, dv, sizeof dv) > 0 && dv[0] == '0', "disable_ipv6 0");
    if (df >= 0)
        close(df);

    /* UDP: an IPv4 socket and a V6ONLY one on its port (wireguard-go's pair):
       the datagram goes to the IPv4 one */
    int p4 = socket(AF_INET, SOCK_DGRAM, 0), p6 = socket(AF_INET6, SOCK_DGRAM | SOCK_NONBLOCK, 0);
    struct sockaddr_in q4 = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_ANY) };
    socklen_t q4l = sizeof q4;
    CHECK(bind(p4, (void *)&q4, sizeof q4) == 0 && getsockname(p4, (void *)&q4, &q4l) == 0, "UDP IPv4 bind");
    struct sockaddr_in6 q6 = { .sin6_family = AF_INET6, .sin6_port = q4.sin_port, .sin6_addr = IN6ADDR_ANY_INIT };
    CHECK(setsockopt(p6, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one) == 0 && bind(p6, (void *)&q6, sizeof q6) == 0,
          "UDP V6ONLY on its port");
    to.sin_port = q4.sin_port;
    CHECK(sendto(u4, "v4", 2, 0, (void *)&to, sizeof to) == 2, "a datagram to the port");
    struct pollfd pq = { p4, POLLIN, 0 };
    CHECK(poll(&pq, 1, 1000) == 1 && recv(p4, g, sizeof g, 0) == 2, "the IPv4 socket has it");
    CHECK(recv(p6, g, sizeof g, 0) == -1 && errno == EAGAIN, "the V6ONLY one not");
    struct sockaddr_in6 q6l = { .sin6_family = AF_INET6, .sin6_port = q4.sin_port, .sin6_addr = IN6ADDR_LOOPBACK_INIT };
    CHECK(sendto(u, "6o", 2, 0, (void *)&q6l, sizeof q6l) == 2, "an IPv6 datagram to the port");
    pq.fd = p6;
    CHECK(poll(&pq, 1, 1000) == 1 && recv(p6, g, sizeof g, 0) == 2 && !memcmp(g, "6o", 2), "the V6ONLY one has it");
    CHECK(recv(p4, g, sizeof g, MSG_DONTWAIT) == -1 && errno == EAGAIN, "the IPv4 one not");

    /* IPV6_RECVERR (iputils' ping asks for it): a closed port's ICMPv6 error, queued with the datagram it was about */
    {
        int er = socket(AF_INET6, SOCK_DGRAM, 0), got = 0;
        socklen_t gl = sizeof got;
        struct sockaddr_in6 no = { .sin6_family = AF_INET6, .sin6_port = htons(7), .sin6_addr = IN6ADDR_LOOPBACK_INIT }, nm;
        CHECK(setsockopt(er, IPPROTO_IPV6, IPV6_RECVERR, &one, sizeof one) == 0 &&
              getsockopt(er, IPPROTO_IPV6, IPV6_RECVERR, &got, &gl) == 0 && got == 1, "IPV6_RECVERR");
        CHECK(sendto(er, "gone", 4, 0, (void *)&no, sizeof no) == 4, "a datagram to a closed port");
        struct pollfd pe = { er, 0, 0 };
        CHECK(poll(&pe, 1, 1000) == 1 && (pe.revents & POLLERR), "POLLERR");
        char d[16], c[128];
        struct iovec iv = { d, sizeof d };
        struct msghdr m = { .msg_name = &nm, .msg_namelen = sizeof nm, .msg_iov = &iv, .msg_iovlen = 1, .msg_control = c, .msg_controllen = sizeof c };
        CHECK(recvmsg(er, &m, MSG_ERRQUEUE) == 4 && !memcmp(d, "gone", 4) && nm.sin6_family == AF_INET6 &&
              nm.sin6_port == htons(7) && !memcmp(&nm.sin6_addr, &no.sin6_addr, 16), "the datagram back, and where it went");
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        struct { uint32_t no; uint8_t origin, type, code, pad; uint32_t info, data; struct sockaddr_in6 from; } ee;
        CHECK(h && h->cmsg_level == IPPROTO_IPV6 && h->cmsg_type == IPV6_RECVERR && h->cmsg_len == CMSG_LEN(sizeof ee), "its control message");
        if (h && h->cmsg_len == CMSG_LEN(sizeof ee)) {
            memcpy(&ee, CMSG_DATA(h), sizeof ee);
            CHECK(ee.no == ECONNREFUSED && ee.origin == 3 && ee.type == 1 && ee.code == 4 && ee.from.sin6_family == AF_INET6 &&
                  !memcmp(&ee.from.sin6_addr, &no.sin6_addr, 16), "ICMPv6 port unreachable, from ::1");
        }
        close(er);
    }

    if (!bad)
        printf("inet6test: ok\n");
    return bad;
}

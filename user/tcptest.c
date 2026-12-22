/* Rainyday: TCP that cannot be guessed or flooded, and the network's
   small holes (tickets 0025, 0031). Root: it makes a TUN and a TAP.
   A TUN (10.78.0.1/24) is the wire; the test plays the hosts behind it,
   writing and reading bare IPv4 packets, as a scapy script would:
   - ISNs: the SYN-ACKs to eight connections from one host do not follow
     each other (the old ISN was an LCG plus ticks: the next one could be
     worked out from the last);
   - a RST one past the next sequence number is ignored, with a challenge
     ACK, and the connection lives (any RST in the window reset it); data
     with an ACK of what was never sent is dropped; an exact RST resets;
   - a bad ACK to a half-open connection gets a RST and the connection
     goes (it stayed: guesses were free);
   - a listener closed under a half-open connection: that one is reset,
     and its ACK then gets a RST (it faulted on a null listener: H4);
   - 1000 spoofed SYNs at a listener with a backlog of 8: a connection
     over the loopback still gets through, and so does one from the TUN
     (SYN cookies; the queue was full for minutes before);
   - a peer's MSS of 0: data still flows (it stalled);
   - ephemeral ports are not consecutive;
   - a ping socket sends echo requests only (EINVAL for another type);
   - an echo request to the subnet's broadcast address is not answered;
     the IP IDs of replies to two hosts are not one counter.
   A TAP (10.79.0.1/24) for ARP: a gratuitous ARP from a stranger is not
   learnt (the first packet to it waits for an ARP request of ours); a
   request for our address from a neighbour is.
   Prints "tcptest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define IFF_TUN_   0x0001
#define IFF_TAP_   0x0002
#define IFF_NO_PI_ 0x1000
#define TUNSETIFF_ _IOW('T', 202, int)

#define US   0x0a4e0001u                /* 10.78.0.1 */
#define PEER 0x0a4e0002u                /* 10.78.0.2 */
#define PEER2 0x0a4e0003u               /* 10.78.0.3 */
#define BCAST 0x0a4e00ffu
#define LOOP 0x7f000001u

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

static int bad, tun;

static void fail(const char *what)
{
    printf("tcptest: FAIL %s (errno %d)\n", what, errno);
    bad = 1;
}

static void nap(long ms)
{
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&t, 0);
}

static uint16_t csum(const uint8_t *p, size_t n, uint32_t s)
{
    for (; n > 1; p += 2, n -= 2)
        s += (uint32_t)(p[0] << 8 | p[1]);
    if (n)
        s += (uint32_t)p[0] << 8;
    while (s >> 16)
        s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)~s;
}

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v); }
static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t get32(const uint8_t *p) { return get16(p) << 16 | get16(p + 2); }

static void ip_hdr(uint8_t *p, uint32_t src, uint32_t dst, int proto, size_t len)
{
    memset(p, 0, 20);
    p[0] = 0x45;
    put16(p + 2, (uint32_t)(20 + len));
    p[8] = 64;
    p[9] = (uint8_t)proto;
    put32(p + 12, src);
    put32(p + 16, dst);
    put16(p + 10, csum(p, 20, 0));
}

/* a TCP segment src:sport -> dst:dport, in through the TUN; mss >= 0: with
   that MSS option */
static void tcp_out(uint32_t src, int sport, uint32_t dst, int dport, uint32_t seq, uint32_t ack,
                    int flags, int mss, const char *data)
{
    uint8_t p[256];
    size_t hl = mss >= 0 ? 24 : 20, n = data ? strlen(data) : 0;
    uint8_t *t = p + 20;
    memset(t, 0, hl);
    put16(t, (uint32_t)sport);
    put16(t + 2, (uint32_t)dport);
    put32(t + 4, seq);
    put32(t + 8, ack);
    t[12] = (uint8_t)((hl / 4) << 4);
    t[13] = (uint8_t)flags;
    put16(t + 14, 65535);
    if (mss >= 0) {
        t[20] = 2;
        t[21] = 4;
        put16(t + 22, (uint32_t)mss);
    }
    memcpy(t + hl, data ? data : "", n);
    uint8_t ph[12 + 256];
    put32(ph, src);
    put32(ph + 4, dst);
    ph[8] = 0;
    ph[9] = 6;
    put16(ph + 10, (uint32_t)(hl + n));
    memcpy(ph + 12, t, hl + n);
    put16(t + 16, csum(ph, 12 + hl + n, 0));
    ip_hdr(p, src, dst, 6, hl + n);
    if (write(tun, p, 20 + hl + n) != (ssize_t)(20 + hl + n))
        fail("write to the TUN");
}

struct seg {
    uint32_t seq, ack;
    int flags;
    size_t dlen;
};

/* the next packet out of the TUN within ms: 1 and its bytes, or 0 */
static int tun_in(uint8_t *p, size_t size, size_t *len, int ms)
{
    struct pollfd pf = { tun, POLLIN, 0 };
    if (poll(&pf, 1, ms) <= 0)
        return 0;
    ssize_t n = read(tun, p, size);
    if (n < 20)
        return 0;
    *len = (size_t)n;
    return 1;
}

/* the next TCP segment from US:sport to dst:dport within ms (others
   are passed over): 1, or 0 */
static int tcp_in(int sport, uint32_t dst, int dport, struct seg *s, int ms)
{
    uint8_t p[2048];
    size_t n;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &t1);
        long left = ms - ((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000);
        if (left <= 0 || !tun_in(p, sizeof p, &n, (int)left))
            return 0;
        size_t ihl = (size_t)(p[0] & 15) * 4;
        if (p[9] != 6 || n < ihl + 20 || get32(p + 16) != dst)
            continue;
        const uint8_t *t = p + ihl;
        if ((int)get16(t) != sport || (int)get16(t + 2) != dport)
            continue;
        s->seq = get32(t + 4);
        s->ack = get32(t + 8);
        s->flags = t[13];
        s->dlen = n - ihl - (size_t)(t[12] >> 4) * 4;
        return 1;
    }
}

static void tun_drain(void)
{
    uint8_t p[2048];
    size_t n;
    while (tun_in(p, sizeof p, &n, 0))
        ;
}

static int if_up(const char *name, uint32_t addr, uint32_t mask)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strncpy(r.ifr_name, name, IFNAMSIZ - 1);
    struct sockaddr_in *a = (struct sockaddr_in *)&r.ifr_addr;
    a->sin_family = AF_INET;
    if (addr) {
        a->sin_addr.s_addr = htonl(addr);
        if (ioctl(s, SIOCSIFADDR, &r) < 0)
            return -1;
        a->sin_addr.s_addr = htonl(mask);
        if (ioctl(s, SIOCSIFNETMASK, &r) < 0)
            return -1;
    }
    if (ioctl(s, SIOCGIFFLAGS, &r) < 0)
        return -1;
    r.ifr_flags |= IFF_UP;
    if (ioctl(s, SIOCSIFFLAGS, &r) < 0)
        return -1;
    close(s);
    return 0;
}

static int tun_make(const char *name, int kind)
{
    int fd = open("/dev/net/tun", O_RDWR);
    if (fd < 0)
        return -1;
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, name);
    r.ifr_flags = (short)(kind | IFF_NO_PI_);
    if (ioctl(fd, TUNSETIFF_, &r) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int listener(uint32_t addr, int port, int backlog)
{
    int l = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(addr) };
    if (l < 0 || bind(l, (struct sockaddr *)&a, sizeof a) || listen(l, backlog))
        fail("listen");
    return l;
}

/* accept within ms: the socket, or -1 */
static int accept_in(int l, int ms)
{
    struct pollfd pf = { l, POLLIN, 0 };
    if (poll(&pf, 1, ms) <= 0)
        return -1;
    return accept(l, 0, 0);
}

/* a handshake from PEER:port to US:lport: the server's ISN, or 0 and a failure */
static uint32_t handshake(int lport, int port, uint32_t seq, int mss)
{
    struct seg s;
    tcp_out(PEER, port, US, lport, seq, 0, F_SYN, mss, 0);
    if (!tcp_in(lport, PEER, port, &s, 1000) || s.flags != (F_SYN | F_ACK) || s.ack != seq + 1) {
        fail("no SYN-ACK");
        return 0;
    }
    tcp_out(PEER, port, US, lport, seq + 1, s.seq + 1, F_ACK, -1, 0);
    return s.seq;
}

/* a stream bind conflicts with any holder of the port, as Linux; with
   SO_REUSEADDR on both, only with a listener (the second audit's low list) */
static void binds(void)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(7390), .sin_addr.s_addr = htonl(0x7F000001) };
    int x = socket(AF_INET, SOCK_STREAM, 0), y = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    if (bind(x, (struct sockaddr *)&a, sizeof a) != 0)
        fail("binds: the first");
    if (bind(y, (struct sockaddr *)&a, sizeof a) != -1 || errno != EADDRINUSE)
        fail("binds: a second to a bound port refused");
    close(x);
    close(y);
    x = socket(AF_INET, SOCK_STREAM, 0);
    y = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(x, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    setsockopt(y, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(x, (struct sockaddr *)&a, sizeof a) != 0 || bind(y, (struct sockaddr *)&a, sizeof a) != 0)
        fail("binds: both with SO_REUSEADDR");
    close(y);
    y = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(y, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (listen(x, 1) != 0 || bind(y, (struct sockaddr *)&a, sizeof a) != -1 || errno != EADDRINUSE)
        fail("binds: not to a listener's, SO_REUSEADDR or not");
    close(x);
    close(y);
}

static void isns(void)
{
    int l = listener(US, 6000, 64);
    uint32_t isn[8];
    for (int i = 0; i < 8; i++) {
        struct seg s;
        tcp_out(PEER, 40000 + i, US, 6000, 1000, 0, F_SYN, 1460, 0);
        if (!tcp_in(6000, PEER, 40000 + i, &s, 1000) || s.flags != (F_SYN | F_ACK)) {
            fail("no SYN-ACK (ISN)");
            return;
        }
        isn[i] = s.seq;
        tcp_out(PEER, 40000 + i, US, 6000, 1001, 0, F_RST, -1, 0);
    }
    int lcg = 0, near = 0;
    for (int i = 0; i < 7; i++) {
        uint32_t guess = isn[i] * 1103515245u + 12345u;    /* the old one, before its ticks */
        lcg += isn[i + 1] - guess < 100000;
        uint32_t d = isn[i + 1] - isn[i];
        near += d < (1u << 24) || -d < (1u << 24);
    }
    if (lcg >= 6)
        fail("the ISNs follow the old LCG: the next can be worked out");
    if (near >= 6)
        fail("the ISNs of consecutive connections are close together");
    close(l);
}

/* RFC 5961: RSTs and ACKs */
static void rsts(void)
{
    int l = listener(US, 6003, 8);
    uint32_t S = 5000000, y = handshake(6003, 41000, S, 1460);
    int a = accept_in(l, 1000);
    if (!y || a < 0) {
        fail("the connection for the RST checks");
        return;
    }
    struct seg s;
    tun_drain();
    tcp_out(PEER, 41000, US, 6003, S + 2, y + 1, F_RST, -1, 0);    /* one past */
    if (!tcp_in(6003, PEER, 41000, &s, 1000) || s.flags != F_ACK || s.ack != S + 1)
        fail("no challenge ACK for a RST one past the next sequence number");
    tcp_out(PEER, 41000, US, 6003, S + 1, y + 1 + 100000, F_ACK | F_PSH, -1, "xx");   /* ACKs what was never sent */
    tcp_out(PEER, 41000, US, 6003, S + 1, y + 1, F_ACK | F_PSH, -1, "hi");
    nap(200);
    char b[16];
    ssize_t n = recv(a, b, sizeof b, MSG_DONTWAIT);
    if (n != 2 || memcmp(b, "hi", 2) != 0) {
        printf("tcptest: read %zd \"%.*s\"\n", n, n > 0 ? (int)n : 0, b);
        fail("after a RST one past, and data with a bad ACK: not just the good data");
    }
    tcp_out(PEER, 41000, US, 6003, S + 3, y + 1, F_RST, -1, 0);    /* exact */
    nap(100);
    n = recv(a, b, sizeof b, MSG_DONTWAIT);
    if (n >= 0 || errno != ECONNRESET)
        fail("an exact RST did not reset");
    close(a);
    close(l);
}

/* a bad ACK to a half-open connection; a listener closed under one */
static void half_open(void)
{
    int l = listener(US, 6004, 8);
    struct seg s;
    tcp_out(PEER, 42000, US, 6004, 7000, 0, F_SYN, 1460, 0);
    if (!tcp_in(6004, PEER, 42000, &s, 1000)) {
        fail("no SYN-ACK (half-open)");
        return;
    }
    uint32_t y = s.seq;
    tcp_out(PEER, 42000, US, 6004, 7001, y + 5, F_ACK, -1, 0);
    if (!tcp_in(6004, PEER, 42000, &s, 1000) || !(s.flags & F_RST))
        fail("no RST for a bad ACK to a half-open connection");
    tcp_out(PEER, 42000, US, 6004, 7001, y + 1, F_ACK, -1, 0);
    nap(100);
    int a = accept(l, 0, 0);
    if (a >= 0) {
        fail("a half-open connection lived through a bad ACK");
        close(a);
    }
    close(l);

    l = listener(US, 6005, 8);
    tun_drain();
    tcp_out(PEER, 43000, US, 6005, 9000, 0, F_SYN, 1460, 0);
    if (!tcp_in(6005, PEER, 43000, &s, 1000)) {
        fail("no SYN-ACK (closed listener)");
        return;
    }
    y = s.seq;
    close(l);
    if (!tcp_in(6005, PEER, 43000, &s, 500) || !(s.flags & F_RST))
        fail("a half-open connection not reset when its listener closed");
    tcp_out(PEER, 43000, US, 6005, 9001, y + 1, F_ACK, -1, 0);     /* (faulted before) */
    if (!tcp_in(6005, PEER, 43000, &s, 1000) || !(s.flags & F_RST))
        fail("no RST for the ACK after the listener closed");
}

static void flood(void)
{
    int l = listener(0, 6002, 8);
    srand(1);
    for (int i = 0; i < 1000; i++) {
        uint32_t src = 0x0a4e0000u | (uint32_t)(10 + rand() % 240);
        tcp_out(src, 1024 + rand() % 60000, US, 6002, (uint32_t)rand(), 0, F_SYN, 1460, 0);
        if (i % 16 == 0)
            tun_drain();
    }
    tun_drain();
    /* over the loopback */
    int c = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(6002), .sin_addr.s_addr = htonl(LOOP) };
    connect(c, (struct sockaddr *)&to, sizeof to);
    struct pollfd pf = { c, POLLOUT, 0 };
    int e = -1;
    socklen_t el = sizeof e;
    if (poll(&pf, 1, 3000) <= 0 || getsockopt(c, SOL_SOCKET, SO_ERROR, &e, &el) || e)
        fail("no connection over the loopback after 1000 spoofed SYNs");
    int a = accept_in(l, 1000);
    if (a < 0)
        fail("nothing to accept after 1000 spoofed SYNs");
    else if (write(c, "x", 1) != 1 || (nap(100), read(a, &e, 4)) != 1)
        fail("no data over the connection made through a SYN flood");
    unsigned char opts[40];
    socklen_t ol = sizeof opts;
    if (a >= 0 && (getsockopt(a, IPPROTO_IP, IP_OPTIONS, opts, &ol) || ol != 0))
        fail("IP_OPTIONS of an accepted connection not empty (sshd drops it)");
    close(a);
    close(c);
    /* and one from the TUN, through a cookie */
    tun_drain();
    struct seg s;
    tcp_out(PEER, 44000, US, 6002, 123456, 0, F_SYN, 1200, 0);
    if (!tcp_in(6002, PEER, 44000, &s, 1000) || s.flags != (F_SYN | F_ACK))
        fail("no SYN-ACK in a SYN flood");
    tcp_out(PEER, 44000, US, 6002, 123457, s.seq + 1, F_ACK | F_PSH, -1, "cookie");
    a = accept_in(l, 1000);
    char b[16];
    if (a < 0 || (nap(100), read(a, b, sizeof b)) != 6 || memcmp(b, "cookie", 6) != 0)
        fail("no connection from the TUN in a SYN flood");
    close(a);
    close(l);
}

static void mss0(void)
{
    int l = listener(US, 6006, 8);
    uint32_t y = handshake(6006, 45000, 3000, 0);
    int a = accept_in(l, 1000);
    if (!y || a < 0) {
        fail("the connection with MSS 0");
        return;
    }
    char buf[200];
    memset(buf, 'm', sizeof buf);
    tun_drain();
    if (write(a, buf, sizeof buf) != (ssize_t)sizeof buf)
        fail("write");
    struct seg s;
    if (!tcp_in(6006, PEER, 45000, &s, 1000) || !s.dlen)
        fail("no data to a peer whose MSS is 0");
    close(a);
    close(l);
}

static void ports(void)
{
    int up = 0;
    uint16_t last = 0;
    for (int i = 0; i < 8; i++) {
        int u = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(9), .sin_addr.s_addr = htonl(LOOP) };
        struct sockaddr_in me;
        socklen_t ml = sizeof me;
        connect(u, (struct sockaddr *)&to, sizeof to);
        getsockname(u, (struct sockaddr *)&me, &ml);
        uint16_t p = ntohs(me.sin_port);
        if (i && (uint16_t)(p - last) < 4)
            up++;
        last = p;
        close(u);
    }
    if (up >= 6)
        fail("the ephemeral ports are consecutive");
}

static void icmp(void)
{
    int p = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(LOOP) };
    uint8_t m[16] = { 13 };             /* a timestamp request */
    if (p < 0)
        fail("a ping socket");
    else if (sendto(p, m, sizeof m, 0, (struct sockaddr *)&to, sizeof to) >= 0 || errno != EINVAL)
        fail("a ping socket sent an ICMP type not an echo request");
    m[0] = 8;
    if (p >= 0 && sendto(p, m, sizeof m, 0, (struct sockaddr *)&to, sizeof to) != sizeof m)
        fail("a ping socket's echo request");
    close(p);

    /* echo requests through the TUN: to the broadcast address, then to us
       from two hosts in turn */
    tun_drain();
    uint32_t from[5] = { PEER, PEER, PEER2, PEER, PEER2 }, dst[5] = { BCAST, US, US, US, US };
    int replies = 0, bcast = 0;
    uint32_t id[5] = { 0 };
    for (int i = 0; i < 5; i++) {
        uint8_t pk[28];
        uint8_t *e = pk + 20;
        memset(e, 0, 8);
        e[0] = 8;
        put16(e + 4, 77);
        put16(e + 6, (uint32_t)i);
        put16(e + 2, csum(e, 8, 0));
        ip_hdr(pk, from[i], dst[i], 1, 8);
        if (write(tun, pk, 28) != 28)
            fail("write an echo request");
        uint8_t r[2048];
        size_t n;
        while (tun_in(r, sizeof r, &n, 300)) {
            if (r[9] != 1 || r[20] != 0)
                continue;
            if (i == 0)
                bcast = 1;
            else
                id[i] = get16(r + 4), replies++;
            break;
        }
    }
    if (bcast)
        fail("an echo request to the broadcast address was answered");
    if (replies != 4)
        fail("echo requests to our address not answered");
    else if (id[2] == id[1] + 1 && id[3] == id[2] + 1 && id[4] == id[3] + 1)
        fail("the IP IDs to two hosts are one counter");
}

/* ARP over a TAP */
#define TAP_US 0x0a4f0001u              /* 10.79.0.1 */
static const uint8_t m1[6] = { 0x02, 0, 0, 0, 0, 0x07 }, m2[6] = { 0x02, 0, 0, 0, 0, 0x08 };
static const uint8_t bc[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

static void arp_out(int tap, const uint8_t *dmac, int op, const uint8_t *sha, uint32_t spa, uint32_t tpa)
{
    uint8_t f[60];
    memset(f, 0, sizeof f);
    memcpy(f, dmac, 6);
    memcpy(f + 6, sha, 6);
    put16(f + 12, 0x0806);
    uint8_t *a = f + 14;
    put16(a, 1);
    put16(a + 2, 0x0800);
    a[4] = 6;
    a[5] = 4;
    put16(a + 6, (uint32_t)op);
    memcpy(a + 8, sha, 6);
    put32(a + 14, spa);
    put32(a + 24, tpa);
    if (write(tap, f, sizeof f) != sizeof f)
        fail("write to the TAP");
}

/* a ping to ip, and what the TAP carries first: 1 an IPv4 frame to mac,
   2 an ARP request, 0 nothing */
static int ping_goes(int tap, uint32_t ip, const uint8_t *mac)
{
    uint8_t f[2048];
    struct pollfd pf = { tap, POLLIN, 0 };
    while (poll(&pf, 1, 0) > 0 && read(tap, f, sizeof f) > 0)
        ;
    int p = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(ip) };
    uint8_t m[8] = { 8 };
    sendto(p, m, sizeof m, 0, (struct sockaddr *)&to, sizeof to);
    close(p);
    while (poll(&pf, 1, 500) > 0) {
        ssize_t n = read(tap, f, sizeof f);
        if (n < 14)
            continue;
        if (get16(f + 12) == 0x0806 && get16(f + 20) == 1 && get32(f + 38) == ip)
            return 2;
        if (get16(f + 12) == 0x0800 && memcmp(f, mac, 6) == 0)
            return 1;
    }
    return 0;
}

static void arp(void)
{
    int tap = tun_make("ta0", IFF_TAP_);
    if (tap < 0 || if_up("ta0", TAP_US, 0xffffff00u) < 0) {
        fail("the TAP");
        return;
    }
    nap(100);
    /* a gratuitous ARP from 10.79.0.7: not for us, not learnt */
    arp_out(tap, bc, 1, m1, 0x0a4f0007u, 0x0a4f0007u);
    if (ping_goes(tap, 0x0a4f0007u, m1) != 2)
        fail("learnt an address from a gratuitous ARP");
    /* a request for our address from 10.79.0.8: learnt */
    arp_out(tap, bc, 1, m2, 0x0a4f0008u, TAP_US);
    if (ping_goes(tap, 0x0a4f0008u, m2) != 1)
        fail("the address in a request for ours not learnt");
    close(tap);
}

int main(void)
{
    tun = tun_make("tt0", IFF_TUN_);
    if (tun < 0) {
        printf("tcptest: skipped (no TUN: not root?)\n");
        return 0;
    }
    if (if_up("lo", 0, 0) < 0 || if_up("tt0", US, 0xffffff00u) < 0) {
        fail("the interfaces up");
        return 1;
    }
    nap(100);
    isns();
    binds();
    rsts();
    mss0();
    ports();
    icmp();
    arp();
    flood();
    half_open();                        /* (last: the old kernel faulted here) */
    if (bad)
        return 1;
    printf("tcptest: ok\n");
    return 0;
}

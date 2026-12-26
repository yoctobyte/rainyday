/* Rainyday: TCP where packets are lost (ticket 0164). A TUN (10.77.0.1/24)
   is the wire; the test plays the host behind it, 10.77.0.2, and loses
   what it likes. Receiving: what comes after a gap is kept, each such
   segment answered at once (three tell the sender), and the gap filled
   gives it all, in order; in any order, overlapping; a segment sent again
   because our ACK was lost is acknowledged again. Sending: the third
   duplicate ACK brings the lost segment, an ACK up to the next one lost
   that one, neither waiting for the timer; after a timeout an ACK of
   everything is taken, the FIN's too. Root. "tcplosstest: ok". The same on
   Linux. */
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
#define IFF_NO_PI_ 0x1000
#define TUNSETIFF_ _IOW('T', 202, int)
#define US   0x0a4d0001u                /* 10.77.0.1 */
#define PEER 0x0a4d0002u                /* 10.77.0.2 */
#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10
#define MSS 500

static int bad, tun;
static void fail(const char *what)
{
    printf("tcplosstest: FAIL %s (errno %d)\n", what, errno);
    bad = 1;
}
static void check(const char *what, int ok) { if (!ok) fail(what); }

static __attribute__((unused)) void nap(long ms)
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


static uint8_t pat(uint32_t i) { return (uint8_t)(i * 7 + (i >> 8) * 3); }

/* a segment from the peer; n bytes of the pattern from place at on */
static void out(int sport, int dport, uint32_t seq, uint32_t ack, int flags, uint32_t at, size_t n)
{
    static uint8_t p[2048], ph[2048];
    size_t hl = flags & F_SYN ? 24 : 20;
    uint8_t *t = p + 20;
    memset(t, 0, hl);
    put16(t, (uint32_t)sport);
    put16(t + 2, (uint32_t)dport);
    put32(t + 4, seq);
    put32(t + 8, ack);
    t[12] = (uint8_t)((hl / 4) << 4);
    t[13] = (uint8_t)flags;
    put16(t + 14, 65535);
    if (flags & F_SYN)
        t[20] = 2, t[21] = 4, put16(t + 22, MSS);
    for (size_t i = 0; i < n; i++)
        t[hl + i] = pat(at + (uint32_t)i);
    put32(ph, PEER);
    put32(ph + 4, US);
    ph[8] = 0, ph[9] = 6;
    put16(ph + 10, (uint32_t)(hl + n));
    memcpy(ph + 12, t, hl + n);
    put16(t + 16, csum(ph, 12 + hl + n, 0));
    ip_hdr(p, PEER, US, 6, hl + n);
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

struct conn { int fd, lport, pport; uint32_t us, peer; };       /* us, peer: each side's first byte */

static int lfd, lport, nextport = 40000;

static int up(struct conn *c)
{
    struct seg s;
    c->lport = lport, c->pport = nextport++;
    c->peer = 1000000u * (uint32_t)(c->pport - 39999) + 1;
    out(c->pport, lport, c->peer - 1, 0, F_SYN, 0, 0);
    if (!tcp_in(lport, PEER, c->pport, &s, 2000) || !(s.flags & F_SYN)) {
        fail("SYN-ACK");
        return -1;
    }
    c->us = s.seq + 1;
    out(c->pport, lport, c->peer, c->us, F_ACK, 0, 0);
    c->fd = accept(lfd, 0, 0);
    return c->fd < 0 ? -1 : 0;
}

static void data(struct conn *c, uint32_t at, size_t n) { out(c->pport, c->lport, c->peer + at, c->us, F_ACK, at, n); }
static void ack(struct conn *c, uint32_t upto) { out(c->pport, c->lport, c->peer, c->us + upto, F_ACK, 0, 0); }

/* the next pure ACK within ms: how far, or -1 */
static long acked(struct conn *c, int ms)
{
    struct seg s;
    return tcp_in(c->lport, PEER, c->pport, &s, ms) ? (long)(s.ack - c->peer) : -1;
}

static long last_ack(struct conn *c, int ms)    /* the last of those that come */
{
    long a = -1, x;
    while ((x = acked(c, ms)) >= 0)
        a = x;
    return a;
}

static int got(struct conn *c, uint32_t at, size_t n)
{
    static uint8_t b[65536];
    size_t k = 0;
    while (k < n) {
        struct pollfd p = { c->fd, POLLIN, 0 };
        if (poll(&p, 1, 1000) <= 0)
            break;
        ssize_t r = read(c->fd, b + k, n - k);
        if (r <= 0)
            break;
        k += (size_t)r;
    }
    if (k != n)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (b[i] != pat(at + (uint32_t)i))
            return 0;
    return 1;
}

static void quiet(struct conn *c) { struct seg s; while (tcp_in(c->lport, PEER, c->pport, &s, 30)) ; }

static void receiving(void)
{
    struct conn c;
    if (up(&c) < 0)
        return;
    data(&c, 0, 500);
    check("the first acknowledged", last_ack(&c, 60) == 500);
    int dups = 0;
    for (int i = 2; i < 6; i++) {       /* (500..1000 lost) */
        data(&c, (uint32_t)i * 500, 500);
        dups += acked(&c, 150) == 500;
    }
    check("each past the gap answered at once", dups == 4);
    check("none given before its time", got(&c, 0, 500) && poll(&(struct pollfd){ c.fd, POLLIN, 0 }, 1, 20) == 0);
    data(&c, 500, 500);
    check("the gap filled: all acknowledged", last_ack(&c, 60) == 3000);
    check("... and given in order", got(&c, 500, 2500));
    /* three gaps, from the end, pieces that overlap */
    data(&c, 7000, 500), data(&c, 5000, 500), data(&c, 5250, 500), data(&c, 6000, 300), data(&c, 4000, 500), data(&c, 3900, 400);
    check("nothing more acknowledged", last_ack(&c, 60) == 3000);
    data(&c, 3000, 500);
    check("up to the first gap", last_ack(&c, 60) == 3500);
    data(&c, 3500, 500), data(&c, 4500, 500);
    check("up to the third", last_ack(&c, 60) == 5750);
    data(&c, 5700, 400), data(&c, 6300, 500), data(&c, 6800, 200);
    check("all of it", last_ack(&c, 60) == 7500);
    check("all in order", got(&c, 3000, 4500));
    /* our ACK lost: the same again, twice */
    data(&c, 7000, 500);
    check("a segment again: acknowledged again", acked(&c, 150) == 7500);
    data(&c, 7000, 500);
    check("... and again", acked(&c, 150) == 7500);
    data(&c, 6500, 500);
    check("an older one too", acked(&c, 150) == 7500);
    /* the whole window past one gap, and more */
    for (int i = 1; i < 60; i++)
        data(&c, 7500 + (uint32_t)i * 500, 500);
    data(&c, 7500, 500);
    check("a window past a gap", last_ack(&c, 100) == 7500 + 60 * 500 && got(&c, 7500, 60 * 500));
    /* the FIN past a gap: given after the data */
    out(c.pport, c.lport, c.peer + 38000, c.us, F_ACK | F_FIN, 38000, 100);
    quiet(&c);
    data(&c, 37500, 500);
    quiet(&c);
    out(c.pport, c.lport, c.peer + 38000, c.us, F_ACK | F_FIN, 38000, 100);
    check("FIN past a gap", last_ack(&c, 60) == 38101 && got(&c, 37500, 600));
    char x;
    check("the end after the data", read(c.fd, &x, 1) == 0);
    close(c.fd);
}

static void put(struct conn *c, uint32_t at, size_t n)
{
    static uint8_t b[65536];
    for (size_t i = 0; i < n; i++)
        b[i] = pat(at + (uint32_t)i);
    check("write", write(c->fd, b, n) == (ssize_t)n);
}

/* a data segment at `at` within ms */
static int sent_at(struct conn *c, uint32_t at, int ms)
{
    struct seg s;
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &b);
        long left = ms - ((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000);
        if (left <= 0 || !tcp_in(c->lport, PEER, c->pport, &s, (int)left))
            return 0;
        if (s.dlen && s.seq - c->us == at)
            return 1;
    }
}

static int all_sent(struct conn *c, uint32_t end)       /* its segments up to end seen */
{
    struct seg s;
    while (tcp_in(c->lport, PEER, c->pport, &s, 500))
        if (s.seq + s.dlen - c->us == end)
            return 1;
    return 0;
}

/* the window after a loss is a few segments, grown again by what is acknowledged: 24 one by one, from `at` */
static uint32_t grow(struct conn *c, uint32_t at)
{
    for (int i = 0; i < 24; i++, at += MSS) {
        put(c, at, MSS);
        if (!sent_at(c, at, 1000)) {
            fail("one segment");
            break;
        }
        ack(c, at + MSS);
    }
    return at;
}

static void sending(void)
{
    struct conn c;
    if (up(&c) < 0)
        return;
    put(&c, 0, 8 * MSS);
    check("eight segments", all_sent(&c, 8 * MSS));
    ack(&c, MSS);                       /* the second and the fifth lost */
    for (int i = 0; i < 4; i++)
        ack(&c, MSS);
    check("the third duplicate ACK: the lost one again, before the timer", sent_at(&c, MSS, 120));
    ack(&c, 4 * MSS);
    check("an ACK up to the next one lost: that one", sent_at(&c, 4 * MSS, 120));
    ack(&c, 8 * MSS);
    quiet(&c);
    put(&c, 8 * MSS, MSS);
    check("and on", sent_at(&c, 8 * MSS, 500));
    ack(&c, 9 * MSS);
    /* the first of four lost, nothing told: the timer; then all acknowledged */
    uint32_t at = grow(&c, 9 * MSS);
    put(&c, at, 4 * MSS);
    check("four segments", all_sent(&c, at + 4 * MSS));
    check("the timer: the first again", sent_at(&c, at, 2000));
    at += 4 * MSS;
    ack(&c, at);
    put(&c, at, MSS);
    check("an ACK of all: on from there", sent_at(&c, at, 150));
    ack(&c, at + MSS);
    /* the same with the FIN */
    at = grow(&c, at + MSS);
    put(&c, at, 3 * MSS);
    check("three segments", all_sent(&c, at + 3 * MSS));
    shutdown(c.fd, SHUT_WR);
    check("the timer: again", sent_at(&c, at, 2000));
    at += 3 * MSS;
    ack(&c, at + 1);
    quiet(&c);
    struct seg s;
    check("the FIN acknowledged too: silence", !tcp_in(c.lport, PEER, c.pport, &s, 1500));
    out(c.pport, c.lport, c.peer, c.us + at + 1, F_ACK | F_FIN, 0, 0);
    char x;
    check("the peer's end", last_ack(&c, 60) == 1 && read(c.fd, &x, 1) == 0);
    close(c.fd);
}

int main(void)
{
    if ((tun = tun_make("tl0", IFF_TUN_)) < 0 || if_up("tl0", US, 0xffffff00u) < 0) {
        fail("the TUN");
        return 1;
    }
    lfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(US) };
    socklen_t l = sizeof a;
    if (bind(lfd, (void *)&a, sizeof a) < 0 || listen(lfd, 8) < 0 || getsockname(lfd, (void *)&a, &l) < 0) {
        fail("listen");
        return 1;
    }
    lport = ntohs(a.sin_port);
    receiving();
    sending();
    printf("tcplosstest: %s\n", bad ? "FAILED" : "ok");
    return bad;
}

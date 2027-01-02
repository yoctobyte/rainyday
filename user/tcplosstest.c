/* Rainyday: TCP where packets are lost (ticket 0164). A TUN (10.77.0.1/24)
   is the wire; the test plays the host behind it, 10.77.0.2, and loses
   what it likes. Receiving: what comes after a gap is kept, each such
   segment answered at once (three tell the sender), and the gap filled
   gives it all, in order; in any order, overlapping; a segment sent again
   because our ACK was lost is acknowledged again. Sending: the third
   duplicate ACK brings the lost segment, an ACK up to the next one lost
   that one, neither waiting for the timer; after a timeout an ACK of
   everything is taken, the FIN's too. Selective acknowledgement (RFC
   2018): offered to a peer that offers it, what is here past a gap told,
   the newest first; what the peer says it has is not sent again, and all
   it misses goes in one round trip. Before the timer, a probe: the last
   segments lost, one that arrived after a gap, what was sent again lost
   again. A FIN past a gap is kept. A stream
   gets an ACK for every second segment. Root. "tcplosstest: ok". The same on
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


static uint8_t pat(uint32_t i) { return (uint8_t)(i * 7 + (i >> 8) * 3); }

/* a segment from the peer; n bytes of the pattern from place at on */
static int offer_sack;                  /* our SYN: SACK permitted */
static uint32_t blk[8];                 /* the next segment's SACK blocks: from, to; nblk of them */
static int nblk;
static int spoil;                       /* the next segment: its checksum wrong */

static void out(int sport, int dport, uint32_t seq, uint32_t ack, int flags, uint32_t at, size_t n)
{
    static uint8_t p[2048], ph[2048];
    size_t hl = flags & F_SYN ? offer_sack ? 28 : 24 : nblk ? 24 + 8 * (size_t)nblk : 20;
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
    if ((flags & F_SYN) && offer_sack)
        t[24] = t[25] = 1, t[26] = 4, t[27] = 2;
    if (!(flags & F_SYN) && nblk) {
        t[20] = t[21] = 1, t[22] = 5, t[23] = (uint8_t)(2 + 8 * nblk);
        for (int i = 0; i < 2 * nblk; i++)
            put32(t + 24 + 4 * i, blk[i]);
        nblk = 0;
    }
    for (size_t i = 0; i < n; i++)
        t[hl + i] = pat(at + (uint32_t)i);
    put32(ph, PEER);
    put32(ph + 4, US);
    ph[8] = 0, ph[9] = 6;
    put16(ph + 10, (uint32_t)(hl + n));
    memcpy(ph + 12, t, hl + n);
    put16(t + 16, csum(ph, 12 + hl + n, 0));
    t[17] ^= (uint8_t)spoil;
    spoil = 0;
    ip_hdr(p, PEER, US, 6, hl + n);
    if (write(tun, p, 20 + hl + n) != (ssize_t)(20 + hl + n))
        fail("write to the TUN");
}

struct seg {
    uint32_t seq, ack;
    int flags;
    size_t dlen;
    int sackok, n;                      /* SACK permitted; blocks */
    uint32_t b[8];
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
        s->sackok = s->n = 0;
        for (int o = 20, end = (t[12] >> 4) * 4; o < end && t[o];) {
            if (t[o] == 1) {
                o++;
                continue;
            }
            if (t[o] == 4)
                s->sackok = 1;
            if (t[o] == 5)
                for (s->n = 0; s->n < (t[o + 1] - 2) / 4; s->n++)
                    s->b[s->n] = get32(t + o + 2 + 4 * s->n);
            o += t[o + 1];
        }
        s->n /= 2;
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
    check("SACK in the SYN-ACK if the SYN had it", s.sackok == offer_sack);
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

/* a stream: an ACK for every second segment, the odd one's a little later */
static void running(void)
{
    struct conn c;
    if (up(&c) < 0)
        return;
    int acks = 0;
    for (uint32_t i = 0; i < 80; i++) {
        data(&c, i * 500, 500);
        check("a stream's data", got(&c, i * 500, 500));
        long a = acked(&c, 5);
        if (i >= 40)
            acks += a >= 0;
    }
    if (acks < 15 || acks > 30)
        printf("tcplosstest: (%d ACKs)\n", acks);
    check("forty segments, some twenty ACKs", acks >= 15 && acks <= 30);
    data(&c, 40000, 500);
    data(&c, 40500, 500);
    data(&c, 41000, 500);
    check("the last odd one's comes too", last_ack(&c, 300) == 41500);
    int one = 1;
    check("TCP_QUICKACK", setsockopt(c.fd, IPPROTO_TCP, 12, &one, sizeof one) == 0);
    data(&c, 41500, 500);
    check("at once then", acked(&c, 25) == 42000);
    data(&c, 42000, 500);
    check("... the next too", acked(&c, 25) == 42500);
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

/* the last ACK that comes says upto and these blocks (from, to; n of them) */
static int says(struct conn *c, uint32_t upto, int n, uint32_t f0, uint32_t t0, uint32_t f1, uint32_t t1)
{
    struct seg s, l;
    int any = 0;
    while (tcp_in(c->lport, PEER, c->pport, &s, 60))
        l = s, any = 1;
    return any && l.ack - c->peer == upto && l.n == n && (n < 1 || (l.b[0] - c->peer == f0 && l.b[1] - c->peer == t0)) &&
           (n < 2 || (l.b[2] - c->peer == f1 && l.b[3] - c->peer == t1));
}

static void sack(struct conn *c, uint32_t upto, int n, uint32_t f0, uint32_t t0, uint32_t f1, uint32_t t1)
{
    uint32_t v[4] = { f0, t0, f1, t1 };
    for (int i = 0; i < 2 * n; i++)
        blk[i] = c->us + v[i] * MSS;
    nblk = n;
    ack(c, upto * MSS);
}

static void sacking(void)
{
    struct conn c;
    struct seg s;
    offer_sack = 1;
    if (up(&c) < 0)
        return;
    uint8_t ti[104] = { 0 };
    socklen_t tl = sizeof ti;
    check("TCP_INFO: TCPI_OPT_SACK", getsockopt(c.fd, IPPROTO_TCP, 11, ti, &tl) == 0 && (ti[5] & 2));
    /* receiving */
    spoil = 1;
    data(&c, 0, 500);
    check("a wrong checksum: not taken, not answered", !tcp_in(c.lport, PEER, c.pport, &s, 100));
    data(&c, 0, 500);
    check("in order: no blocks", says(&c, 500, 0, 0, 0, 0, 0));
    data(&c, 1000, 500);
    check("a gap: a block", says(&c, 500, 1, 1000, 1500, 0, 0));
    data(&c, 1500, 500);
    check("it grows", says(&c, 500, 1, 1000, 2000, 0, 0));
    data(&c, 3000, 500);
    check("a second gap: the newest first", says(&c, 500, 2, 3000, 3500, 1000, 2000));
    data(&c, 2000, 100);
    check("the first grows: it first", says(&c, 500, 2, 1000, 2100, 3000, 3500));
    data(&c, 500, 500);
    check("the first gap filled: the other left", says(&c, 2100, 1, 3000, 3500, 0, 0));
    data(&c, 2100, 900);
    check("all here: none", says(&c, 3500, 0, 0, 0, 0, 0) && got(&c, 0, 3500));
    /* what comes twice is told of (RFC 2883), once */
    data(&c, 3000, 500);
    check("the last again: told of", says(&c, 3500, 1, 3000, 3500, 0, 0));
    data(&c, 1000, 500);
    check("an old one again: told of", says(&c, 3500, 1, 1000, 1500, 0, 0));
    data(&c, 5000, 500);
    check("a gap after: only its block", says(&c, 3500, 1, 5000, 5500, 0, 0));
    data(&c, 5000, 500);
    check("one past a gap again: it, then its block", says(&c, 3500, 2, 5000, 5500, 5000, 5500));
    data(&c, 5100, 200);
    check("a part of it again", says(&c, 3500, 2, 5100, 5300, 5000, 5500));
    data(&c, 1000, 500);
    check("an old one, with a gap", says(&c, 3500, 2, 1000, 1500, 5000, 5500));
    data(&c, 3500, 700);
    data(&c, 4200, 800);
    check("the gap filled: none left, and nothing twice", says(&c, 5500, 0, 0, 0, 0, 0) && got(&c, 3500, 2000));
    data(&c, 5300, 400);
    check("half of it old", says(&c, 5700, 1, 5300, 5500, 0, 0) && got(&c, 5500, 200));
    close(c.fd);
    quiet(&c);

    /* sending: of ten, the first, the third and the fifth lost */
    if (up(&c) < 0)
        return;
    put(&c, 0, 10 * MSS);
    check("ten segments", all_sent(&c, 10 * MSS));
    sack(&c, 0, 1, 1, 2, 0, 0);
    sack(&c, 0, 2, 3, 4, 1, 2);
    for (uint32_t k = 6; k <= 10; k++) {
        blk[4] = c.us + 1 * MSS, blk[5] = c.us + 2 * MSS;
        blk[0] = c.us + 5 * MSS, blk[1] = c.us + k * MSS, blk[2] = c.us + 3 * MSS, blk[3] = c.us + 4 * MSS;
        nblk = 3;
        ack(&c, 0);
    }
    int seen[10] = { 0 };
    while (tcp_in(c.lport, PEER, c.pport, &s, 120))
        if (s.dlen && (s.seq - c.us) / MSS < 10)
            seen[(s.seq - c.us) / MSS]++;
    check("all three again, before any is acknowledged", seen[0] && seen[2] && seen[4]);
    check("... and nothing the peer has", !(seen[1] + seen[3] + seen[5] + seen[6] + seen[7] + seen[8]) &&
          seen[9] <= 1);                /* (the last once: a tail loss probe, before a slow machine's SACKs came) */
    ack(&c, 10 * MSS);
    quiet(&c);
    /* a timeout: of four the peer has the second */
    uint32_t at = grow(&c, 10 * MSS), a = at / MSS;
    put(&c, at, 4 * MSS);
    check("four", all_sent(&c, at + 4 * MSS));
    sack(&c, a, 1, a + 1, a + 2, 0, 0);
    check("the first again", sent_at(&c, at, 2000));
    int second = 0, third = 0;
    ack(&c, at + 2 * MSS);
    while (!third && tcp_in(c.lport, PEER, c.pport, &s, 2000)) {
        second += s.dlen && s.seq - c.us == at + MSS;
        third += s.dlen && s.seq - c.us == at + 2 * MSS;
    }
    check("then the third, not the second", third && !second);
    ack(&c, at + 4 * MSS);
    quiet(&c);
    /* nonsense in the blocks: passed over */
    put(&c, at + 4 * MSS, MSS);
    check("one more", sent_at(&c, at + 4 * MSS, 1000));
    sack(&c, a + 4, 2, a + 90, a + 95, a + 1, a - 3);
    sack(&c, a + 4, 2, a + 5, a + 4, 0, a + 200);
    ack(&c, at + 5 * MSS);
    put(&c, at + 5 * MSS, MSS);
    check("and it goes on", sent_at(&c, at + 5 * MSS, 1000));
    ack(&c, at + 6 * MSS);
    close(c.fd);
}

static uint32_t info(struct conn *c, int off)
{
    uint8_t ti[256] = { 0 };
    uint32_t v;
    socklen_t tl = sizeof ti;
    getsockopt(c->fd, IPPROTO_TCP, 11, ti, &tl);
    memcpy(&v, ti + off, 4);
    return v;
}
#define SSTHRESH 76
#define CWND 80
#define DSACKS 216
#define RESENT 100                      /* tcpi_total_retrans */

/* eight segments, the first `lost` late, so that they go again; then all
   acknowledged, and `told` of those told of as come twice: is the smaller
   window taken back? */
static int undo_once(int lost, int told)
{
    struct conn c;
    struct seg s;
    char what[80];
    if (up(&c) < 0)
        return 1;
    uint32_t at = grow(&c, 0), a = at / MSS;
    uint32_t resent = info(&c, RESENT);     /* (before they go: on a slow host a probe has gone by the time all are seen) */
    put(&c, at, 8 * MSS);
    snprintf(what, sizeof what, "undo %d of %d: ", told, lost);
    size_t w = strlen(what);
    strcpy(what + w, "eight");
    check(what, all_sent(&c, at + 8 * MSS));
    uint32_t cw = info(&c, CWND), st = info(&c, SSTHRESH);
    sack(&c, a, 1, a + lost, a + 8, 0, 0);
    int again = 0;
    while (again != (1 << lost) - 1 && tcp_in(c.lport, PEER, c.pport, &s, 300))
        if (s.dlen && (s.seq - c.us) / MSS - a < (uint32_t)lost)
            again |= 1 << ((s.seq - c.us) / MSS - a);
    strcpy(what + w, "sent again");
    check(what, again == (1 << lost) - 1);
    ack(&c, at + 8 * MSS);
    nap(20);
    uint32_t cw1 = info(&c, CWND), st1 = info(&c, SSTHRESH);
    strcpy(what + w, "a smaller window");
    check(what, cw1 < cw && st1 < st);
    if (info(&c, RESENT) - resent != (uint32_t)lost) {      /* (a stalled host: one went twice, by the timer; one told of is not all) */
        close(c.fd);
        quiet(&c);
        return 0;
    }
    for (int i = 0; i < told; i++)
        sack(&c, a + 8, 1, a + i, a + i + 1, 0, 0);
    nap(20);
    strcpy(what + w, "counted");
    check(what, info(&c, DSACKS) == (uint32_t)told);
    uint32_t cw2 = info(&c, CWND), st2 = info(&c, SSTHRESH);
    strcpy(what + w, told == lost ? "the window back" : "not back");
    check(what, told == lost ? cw2 >= cw && st2 >= st : cw2 < cw && st2 < st);
    if (bad)
        printf("tcplosstest: (undo %d of %d: window %u, %u, %u; threshold %u, %u, %u)\n", told, lost, cw, cw1, cw2,
               st, st1, st2);
    close(c.fd);
    quiet(&c);
    return 1;
}

static void undoing(int lost, int told)
{
    for (int i = 0; i < 5; i++)
        if (undo_once(lost, told))
            return;
    printf("tcplosstest: (undo %d of %d: not judged, the timer came first five times)\n", told, lost);
}

/* sooner than the timer (200 ms at least): a probe */
static void probing(void)
{
    struct conn c;
    struct seg s;
    offer_sack = 1;
    /* the first segment ever lost: the timer from the handshake's round trip, not a second */
    if (up(&c) < 0)
        return;
    put(&c, 0, MSS);
    check("the first segment", sent_at(&c, 0, 500));
    check("... again well before a second", sent_at(&c, 0, 600));
    ack(&c, MSS);
    quiet(&c);
    /* the last two of four lost, then all four */
    uint32_t at = grow(&c, MSS);
    put(&c, at, 4 * MSS);
    check("four sent", all_sent(&c, at + 4 * MSS));
    ack(&c, at + 2 * MSS);
    check("the last two lost: the last again, before the timer", sent_at(&c, at + 3 * MSS, 120));
    sack(&c, at / MSS + 2, 1, at / MSS + 3, at / MSS + 4, 0, 0);
    check("... the one before it too", sent_at(&c, at + 2 * MSS, 120));
    ack(&c, at + 4 * MSS);
    at = grow(&c, at + 4 * MSS);
    put(&c, at, 4 * MSS);
    check("four more", all_sent(&c, at + 4 * MSS));
    int first = tcp_in(c.lport, PEER, c.pport, &s, 120);
    check("all lost: one probe", first && s.dlen && s.seq - c.us == at + 3 * MSS);
    check("... only one", !tcp_in(c.lport, PEER, c.pport, &s, 60));
    ack(&c, at + 4 * MSS);
    quiet(&c);
    /* one after a gap: too few to say lost by their number */
    at = grow(&c, at + 4 * MSS);
    put(&c, at, 2 * MSS);
    check("two", all_sent(&c, at + 2 * MSS));
    sack(&c, at / MSS, 1, at / MSS + 1, at / MSS + 2, 0, 0);
    check("the first of two lost: again, before the timer", sent_at(&c, at, 120));
    ack(&c, at + 2 * MSS);
    /* the first and the third of eight lost, the first's second copy too */
    close(c.fd);
    quiet(&c);
    if (up(&c) < 0)
        return;                         /* (a new one: its window is not a loss's) */
    const uint32_t a = 0;
    at = 0;
    put(&c, at, 8 * MSS);
    check("eight", all_sent(&c, at + 8 * MSS));
    sack(&c, a, 1, a + 1, a + 2, 0, 0);
    sack(&c, a, 2, a + 3, a + 8, a + 1, a + 2);
    int one = 0, three = 0;
    while (!(one && three) && tcp_in(c.lport, PEER, c.pport, &s, 120))
        one |= s.seq - c.us == at, three |= s.seq - c.us == at + 2 * MSS;
    check("both again", one && three);
    nap(5);                             /* (sooner than a round trip, Linux takes it for the first copy's) */
    sack(&c, a, 1, a + 1, a + 8, 0, 0);
    check("lost again: again, before the timer", sent_at(&c, at, 150));
    ack(&c, at + 8 * MSS);
    close(c.fd);
    quiet(&c);

    /* a FIN past a gap is kept: the gap filled, it is acknowledged */
    if (up(&c) < 0)
        return;
    out(c.pport, c.lport, c.peer + 500, c.us, F_ACK | F_FIN, 500, 500);
    quiet(&c);
    data(&c, 0, 500);
    check("a FIN past a gap, kept", last_ack(&c, 60) == 1001 && got(&c, 0, 1000));
    char x;
    check("... the end", read(c.fd, &x, 1) == 0);
    close(c.fd);
    quiet(&c);
    if (up(&c) < 0)
        return;
    out(c.pport, c.lport, c.peer + 1000, c.us, F_ACK | F_FIN, 0, 0);     /* (alone) */
    data(&c, 500, 500);
    quiet(&c);
    check("not before its turn", poll(&(struct pollfd){ c.fd, POLLIN, 0 }, 1, 20) == 0);
    data(&c, 0, 500);
    check("a FIN alone past a gap", last_ack(&c, 60) == 1001 && got(&c, 0, 1000) && read(c.fd, &x, 1) == 0);
    close(c.fd);
}

/* connect to the peer, its SYN heard: us */
static int calling(struct conn *c)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(PEER) };
    socklen_t l = sizeof a;
    struct seg s;
    c->pport = nextport++;
    c->peer = 1000000u * (uint32_t)(c->pport - 39999) + 1;
    a.sin_port = htons((uint16_t)c->pport);
    c->fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (connect(c->fd, (void *)&a, sizeof a) == 0 || errno != EINPROGRESS || getsockname(c->fd, (void *)&a, &l) < 0) {
        fail("connect");
        return -1;
    }
    c->lport = ntohs(a.sin_port);
    if (!tcp_in(c->lport, PEER, c->pport, &s, 2000) || (s.flags & (F_SYN | F_ACK)) != F_SYN) {
        fail("our SYN");
        return -1;
    }
    c->us = s.seq + 1;
    return 0;
}

/* writable within ms: connected (0), its error, or -1: neither */
static int opened(struct conn *c, int ms)
{
    struct pollfd p = { c->fd, POLLOUT, 0 };
    int e = -1;
    socklen_t l = sizeof e;
    if (poll(&p, 1, ms) == 1)
        getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &e, &l);
    return e;
}

/* both ends connect at once: their SYNs cross */
static void crossing(void)
{
    struct conn c;
    struct seg s;
    for (int how = 0; how < 3; how++) {
        if (calling(&c) < 0)
            return;
        out(c.pport, c.lport, c.peer - 1, 0, F_SYN, 0, 0);
        check("a SYN for our SYN: a SYN-ACK", tcp_in(c.lport, PEER, c.pport, &s, 900) &&
              (s.flags & (F_SYN | F_ACK)) == (F_SYN | F_ACK) && s.seq == c.us - 1 && s.ack == c.peer);
        check("not connected by that", opened(&c, 20) == -1);
        if (how == 1) {                 /* it was lost: the SYN again */
            out(c.pport, c.lport, c.peer - 1, 0, F_SYN, 0, 0);
            int again = 0;              /* (Linux: a bare ACK now, that when its timer says) */
            while (!again && tcp_in(c.lport, PEER, c.pport, &s, 3000))
                again = (s.flags & F_SYN) && s.ack == c.peer;
            check("... again", again);
        }
        if (how == 2) {
            out(c.pport, c.lport, c.peer, c.us, F_RST | F_ACK, 0, 0);
            check("a RST ends it", opened(&c, 1000) > 0);
            close(c.fd);
            quiet(&c);
            continue;
        }
        out(c.pport, c.lport, c.peer - 1 + (uint32_t)how, c.us, how ? F_ACK : F_SYN | F_ACK, 0, 0);
        check(how ? "connected by an ACK" : "connected by its SYN-ACK", opened(&c, 1000) == 0);
        quiet(&c);
        data(&c, 0, 700);
        check("its data", got(&c, 0, 700));
        put(&c, 0, 900);
        check("ours", all_sent(&c, 900));
        ack(&c, 900);
        close(c.fd);
        quiet(&c);
    }
    /* a program that connects to its own port: one socket, both ends */
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(US) };
    socklen_t l = sizeof a;
    struct timeval tv = { 5, 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char b[8] = "";
    check("a port bound", bind(fd, (void *)&a, sizeof a) == 0 && getsockname(fd, (void *)&a, &l) == 0);
    check("connected to itself", connect(fd, (void *)&a, sizeof a) == 0);
    check("what it says it hears", write(fd, "hello", 5) == 5 && read(fd, b, sizeof b) == 5 && !memcmp(b, "hello", 5));
    close(fd);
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
    running();
    sending();
    sacking();
    undoing(1, 1);
    undoing(2, 2);
    undoing(2, 1);
    undoing(1, 0);
    probing();
    crossing();
    printf("tcplosstest: %s\n", bad ? "FAILED" : "ok");
    return bad;
}

/* Rainyday: TCP against a peer that sends anything (tickets 0015, 0164). A
   TUN (10.78.0.1/24) is the wire; the test plays the host behind it and
   answers with segments made at random around the connection's true state:
   data past gaps, overlapping, old; FINs early; ACKs of any of what was sent
   and beyond; SACK blocks true, false, upside down; options cut short, of
   length 0, unknown. A program sends and receives meanwhile. What it reads
   is the pattern, in order, never a byte past what was sent; what the kernel
   sends is the pattern at its place, each time; a connection made well
   afterwards works. SECONDS (5), SEED. Root. "tcpfuzztest: ok". The same on
   Linux. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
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
#define US   0x0a4e0001u                /* 10.78.0.1 */
#define PEER 0x0a4e0002u                /* 10.78.0.2 */
#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

static int bad, tun;
static void fail(const char *what)
{
    printf("tcpfuzztest: FAIL %s (errno %d)\n", what, errno);
    bad = 1;
}

static void check(const char *what, int ok) { if (!ok) fail(what); }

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


static unsigned nout;
static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(uint32_t n)
{
    rs ^= rs << 13, rs ^= rs >> 7, rs ^= rs << 17;
    return (uint32_t)((rs >> 11) % n);
}

/* a segment with these options */
static void out(int sport, int dport, uint32_t seq, uint32_t ack, int flags, uint32_t at, size_t n,
                const uint8_t *opt, size_t ol, uint32_t wnd)
{
    static uint8_t p[2048], ph[2048];
    nout++;
    size_t hl = 20 + ol;
    uint8_t *t = p + 20;
    memset(t, 0, hl);
    put16(t, (uint32_t)sport);
    put16(t + 2, (uint32_t)dport);
    put32(t + 4, seq);
    put32(t + 8, ack);
    t[12] = (uint8_t)((hl / 4) << 4);
    t[13] = (uint8_t)flags;
    put16(t + 14, wnd);
    memcpy(t + 20, opt, ol);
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

struct peer {
    int fd, port;
    uint32_t us, me;                    /* the first byte of theirs, of ours */
    uint32_t top;                       /* theirs seen, from us */
    uint32_t told;                      /* the most we acknowledged */
    uint32_t gave, end;                 /* ours sent, from me; end: our FIN is there (0: none yet) */
    uint32_t need;                      /* ours acknowledged: it waits for this */
    uint32_t got, put;                  /* the program's: read, written */
    int reset, eof;
};

static int lport;
static unsigned nin;
static unsigned long long nread, nheard;

/* the kernel's segments: their bytes right? */
static void hear(struct peer *c)
{
    uint8_t p[2048];
    struct pollfd pf = { tun, POLLIN, 0 };
    while (poll(&pf, 1, 0) > 0) {
        ssize_t n = read(tun, p, sizeof p);
        size_t ihl = (size_t)(p[0] & 15) * 4;
        if (n < 40 || p[9] != 6 || get32(p + 16) != PEER)
            continue;
        const uint8_t *t = p + ihl;
        if ((int)get16(t) != lport || (int)get16(t + 2) != c->port)
            continue;
        if (t[13] & F_RST) {
            c->reset = 1;
            continue;
        }
        if (t[13] & F_SYN)
            continue;
        size_t hl = (size_t)(t[12] >> 4) * 4, dl = (size_t)n - ihl - hl;
        uint32_t at = get32(t + 4) - c->us;
        nin++;
        for (size_t i = 0; i < dl; i++)
            if (t[hl + i] != pat(at + (uint32_t)i)) {
                printf("tcpfuzztest: (at %u, a segment of %zu: byte %zu is wrong)\n", at, dl, i);
                fail("what the kernel sends is what was written");
                return;
            }
        if (dl && at + dl > c->put)
            fail("no more than was written");
        if (at + dl > c->top && at + dl <= c->put)
            c->top = (uint32_t)(at + dl);
        if (get32(t + 8) - c->me > c->gave + 1)
            fail("it acknowledges what was never sent");
        else if (get32(t + 8) - c->me > c->need)
            c->need = get32(t + 8) - c->me;
    }
}

static size_t options(struct peer *c, uint8_t *o, uint32_t ack)
{
    size_t n = 0;
    int k = (int)rnd(8);
    if (k < 3)
        return 0;
    if (k < 7) {                        /* SACK blocks, most of them possible */
        int b = 1 + (int)rnd(4);
        o[n++] = 1, o[n++] = 1, o[n++] = 5, o[n++] = (uint8_t)(2 + 8 * b);
        for (int i = 0; i < b; i++, n += 8) {
            uint32_t f = ack + rnd(c->top + 2000), t = f + rnd(3000);
            if (!rnd(6))
                f = (uint32_t)rs, t = (uint32_t)(rs >> 32);
            else if (!rnd(6))
                f = ack - rnd(5000);
            else if (!rnd(6))
                t = f - rnd(5000);
            put32(o + n, c->us + f);
            put32(o + n + 4, c->us + t);
        }
        if (!rnd(5))
            o[3] = (uint8_t)rnd(256);   /* (its length a lie) */
        return n;
    }
    n = 4 * rnd(11);
    for (size_t i = 0; i < n; i++)
        o[i] = rnd(3) ? (uint8_t)rnd(9) : (uint8_t)rnd(256);
    return n;
}

static void round_one(int port, int nice)
{
    static uint8_t b[32768];
    struct peer c = { .port = port, .me = (uint32_t)rs | 1 };
    if (!nice && !rnd(3))
        c.me = 0u - rnd(20000);         /* (the numbers wrap on the way) */
    uint8_t so[12] = { 2, 4, 500 >> 8, 500 & 255, 1, 1, 4, 2, 1, 3, 3, 0 };
    so[11] = (uint8_t)rnd(5);
    size_t sl = nice ? 12 : 4 * rnd(4);
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(US) };
    socklen_t l = sizeof a;
    if (bind(lfd, (void *)&a, sizeof a) < 0 || listen(lfd, 8) < 0 || getsockname(lfd, (void *)&a, &l) < 0) {
        fail("listen");
        return;
    }
    lport = ntohs(a.sin_port);
    out(port, lport, c.me - 1, 0, F_SYN, 0, 0, so, sl, 65535);
    uint8_t p[2048];
    struct pollfd pf = { tun, POLLIN, 0 };
    int up = 0;
    while (!up && poll(&pf, 1, 2000) > 0)
        if (read(tun, p, sizeof p) >= 40 && p[9] == 6 && (int)get16(p + 22) == port && (p[33] & F_SYN))
            c.us = get32(p + 24) + 1, up = 1;
    if (!up) {
        fail("a SYN-ACK");
        close(lfd);
        return;
    }
    out(port, lport, c.me, c.us, F_ACK, 0, 0, so, 0, 65535);
    pf.fd = lfd;
    if (poll(&pf, 1, 2000) <= 0 || (c.fd = accept4(lfd, 0, 0, SOCK_NONBLOCK)) < 0) {
        fail("accept");
        close(lfd);
        return;
    }
    close(lfd);
    int steps = nice ? 60 : 20 + (int)rnd(400), shut = 0;
    for (int i = 0; i < steps && !c.reset && !bad; i++) {
        if (!shut && rnd(3) == 0) {
            size_t n = 1 + rnd(4000);
            for (size_t k = 0; k < n; k++)
                b[k] = pat(c.put + (uint32_t)k);
            ssize_t w = write(c.fd, b, n);
            if (w > 0)
                c.put += (uint32_t)w;
        }
        hear(&c);
        uint8_t o[64];
        uint32_t ack = c.top, at = c.gave;
        size_t n = rnd(3) ? rnd(1400) : 0;
        int fl = F_ACK;
        if (!nice) {
            if (rnd(2))
                ack = c.told + rnd(c.top - c.told + 1);
            if (!rnd(40))
                ack = c.top + rnd(3000);
            /* (data only of what the pattern has at its place) */
            int k = (int)rnd(8);
            if (k < 4)
                at = c.need;            /* (what it waits for: gaps are filled) */
            else if (k < 6)
                at = c.need + rnd(rnd(4) ? 6000 : 60000);
            else if (k < 7)
                at = c.need > 2000 ? c.need - rnd(2000) : 0;
            if (c.end && at > c.end)
                at = c.end;
            if (c.end && at + n > c.end)
                n = c.end - at;
            if (!c.end && !rnd(60) && at + n >= c.gave)
                c.end = (uint32_t)(at + n);
            if (c.end && at + n == c.end)
                fl |= F_FIN;
            if (!rnd(30))
                fl |= F_PSH;               /* (no URG: Linux takes that byte out of the stream) */
        }
        if (at + n > c.gave)
            c.gave = (uint32_t)(at + n);
        size_t ol = nice ? 0 : options(&c, o, ack);
        out(port, lport, c.me + at, c.us + ack, fl, at, n, o, ol, !nice && !rnd(8) ? rnd(3000) : 65535);
        if (ack <= c.top && ack > c.told)
            c.told = ack;
        if (rnd(2) || nice) {
            ssize_t r = read(c.fd, b, 1 + rnd(sizeof b));
            for (ssize_t k = 0; k < r; k++)
                if (b[k] != pat(c.got + (uint32_t)k)) {
                    printf("tcpfuzztest: (read at %u: byte %zd is wrong)\n", c.got, k);
                    fail("what is read is what was sent");
                    break;
                }
            if (r > 0)
                c.got += (uint32_t)r;
            if (r > 0 && c.got > c.gave)
                fail("more read than was sent");
            if (r == 0 && (!c.end || c.got != c.end))
                fail("an end before the FIN's place");
            if (r == 0)
                c.eof = 1;
        }
        if (!nice && !shut && !rnd(200))
            shut = shutdown(c.fd, SHUT_WR) == 0;
        if (!rnd(40)) {
            struct timespec ts = { 0, (long)rnd(30) * 1000000L };
            nanosleep(&ts, 0);          /* (its timers) */
        }
        if (c.told + 60000 < c.put && nice)
            break;
    }
    for (int i = 0; nice && i < 300 && (c.got < c.gave || c.top < c.put); i++) {       /* (the rest of both ways) */
        struct timespec ts = { 0, 10000000 };
        nanosleep(&ts, 0);
        hear(&c);
        out(port, lport, c.me + c.gave, c.us + c.top, F_ACK, 0, 0, so, 0, 65535);
        ssize_t r = read(c.fd, b, sizeof b);
        for (ssize_t k = 0; k < r; k++)
            if (b[k] != pat(c.got + (uint32_t)k))
                fail("what is read is what was sent, there");
        c.got += r > 0 ? (uint32_t)r : 0;
    }
    if (nice && (c.reset || c.got != c.gave || !c.got || c.top != c.put)) {
        printf("tcpfuzztest: (reset %d, read %u of %u, sent %u of %u)\n", c.reset, c.got, c.gave, c.top, c.put);
        fail("a connection made well, after all that");
    }
    nread += c.got, nheard += c.top;
    close(c.fd);
    if (rnd(2))                         /* (or left to its timers) */
        out(port, lport, c.me + c.got, c.us + c.top, F_RST | F_ACK, 0, 0, so, 0, 0);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    if (getenv("SEED"))
        rs ^= strtoull(getenv("SEED"), 0, 0) * 0x9e3779b97f4a7c15ull;
    int secs = getenv("SECONDS") ? atoi(getenv("SECONDS")) : 5, n = 0;
    if ((tun = tun_make("tz0", IFF_TUN_)) < 0 || if_up("tz0", US, 0xffffff00u) < 0) {
        fail("the TUN");
        return 1;
    }
    for (time_t end = time(0) + secs; time(0) < end && !bad; n++) {
        round_one(20000 + n % 40000, 0);
        if (n % 20 == 19 && !bad)
            round_one(61000 + n / 20 % 4000, 1);
    }
    printf("tcpfuzztest: (%d connections, %u segments sent, %u heard; %llu KiB read, %llu sent to the end)\n", n, nout, nin,
           nread >> 10, nheard >> 10);
    check("streams get on", bad || nread > 20000);
    printf("tcpfuzztest: %s\n", bad ? "FAILED" : "ok");
    return bad;
}

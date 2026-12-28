/* Rainyday: TCP against a peer that sends anything (tickets 0015, 0164). A
   TUN (10.78.0.1/24) is the wire; the test plays the host behind it and
   answers with segments made at random around the connection's true state:
   data past gaps, overlapping, old; FINs early; ACKs of any of what was sent
   and beyond; SACK blocks true, false, upside down; options cut short, of
   length 0, unknown. A program sends and receives meanwhile. What it reads
   is the pattern, in order, never a byte past what was sent; what the kernel
   sends is the pattern at its place, each time; a connection made well
   afterwards works. Over IPv4 and IPv6, connections made to the program and
   by it (junk answers to its SYN before the true one; some with a
   SYN of the peer's crossing it). Half of
   the time, on a kernel booted with selftest.probe=1, some of its
   allocations fail: anything may be lost then, nothing may be wrong, and the
   connections made well (without failures) still work. SECONDS (5), SEED. Root. "tcpfuzztest: ok". The same on
   Linux. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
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
static int tight;                       /* one kmalloc in so many fails while a connection is fuzzed (0: none) */

/* Rainyday booted with selftest.probe=1: one kernel allocation in n finds no memory (0: as usual). 0, or -1: no such thing */
static int fail_one_in(int n)
{
    static int fd = -2;                 /* (kept: opening it may be what fails) */
    char v[32];
    int k = snprintf(v, sizeof v, "kmalloc %d", n), r = -1;
    if (fd == -2)
        fd = open("/proc/sys/debug/probe", O_WRONLY | O_CLOEXEC);
    for (int i = 0; fd >= 0 && i < 1000 && r < 0; i++)  /* (so may the write that ends it) */
        r = pwrite(fd, v, (size_t)k, 0) == k ? 0 : -1;
    return r;
}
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

static int six;                         /* this connection is over IPv6: fd78::1, the peer fd78::2 */
static const uint8_t us6[16] = { 0xfd, 0x78, [15] = 1 }, peer6[16] = { 0xfd, 0x78, [15] = 2 };

static int addr6(const char *name)
{
    struct { struct nlmsghdr h; struct ifaddrmsg a; struct rtattr r; uint8_t ip[16]; } m;
    memset(&m, 0, sizeof m);
    m.h.nlmsg_len = sizeof m;
    m.h.nlmsg_type = RTM_NEWADDR;
    m.h.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK | NLM_F_CREATE;
    m.a.ifa_family = AF_INET6;
    m.a.ifa_prefixlen = 64;
    m.a.ifa_flags = 0x02;               /* IFA_F_NODAD */
    m.a.ifa_index = if_nametoindex(name);
    m.r.rta_type = IFA_LOCAL;
    m.r.rta_len = 4 + 16;
    memcpy(m.ip, us6, 16);
    int fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    struct { struct nlmsghdr h; struct nlmsgerr e; char more[256]; } a;
    int ok = send(fd, &m, sizeof m, 0) == (ssize_t)sizeof m && recv(fd, &a, sizeof a, 0) > 0 && a.h.nlmsg_type == NLMSG_ERROR;
    errno = ok ? -a.e.error : errno;
    close(fd);
    return ok && !a.e.error ? 0 : -1;
}

/* the TCP segment in a packet to the peer: its length, or 0 */
static size_t tcp_of(const uint8_t *p, ssize_t n, const uint8_t **t)
{
    if (six) {
        if (n < 60 || p[0] >> 4 != 6 || p[6] != 6 || memcmp(p + 24, peer6, 16))
            return 0;
        *t = p + 40;
        return (size_t)n - 40;
    }
    size_t ihl = (size_t)(p[0] & 15) * 4;
    if (n < 40 || p[0] >> 4 != 4 || p[9] != 6 || get32(p + 16) != PEER)
        return 0;
    *t = p + ihl;
    return (size_t)n - ihl;
}

static int sa_of(struct sockaddr_storage *a, int peer, int port)
{
    memset(a, 0, sizeof *a);
    a->ss_family = six ? AF_INET6 : AF_INET;
    if (six) {
        struct sockaddr_in6 *x = (void *)a;
        memcpy(&x->sin6_addr, peer ? peer6 : us6, 16);
        x->sin6_port = htons((uint16_t)port);
        return sizeof *x;
    }
    struct sockaddr_in *x = (void *)a;
    x->sin_addr.s_addr = htonl(peer ? PEER : US);
    x->sin_port = htons((uint16_t)port);
    return sizeof *x;
}

/* a segment with these options */
static void out(int sport, int dport, uint32_t seq, uint32_t ack, int flags, uint32_t at, size_t n,
                const uint8_t *opt, size_t ol, uint32_t wnd)
{
    static uint8_t p[2048], ph[2048];
    nout++;
    size_t hl = 20 + ol, ip = six ? 40 : 20, pl = six ? 40 : 12;
    uint8_t *t = p + ip;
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
    memset(ph, 0, pl);
    if (six) {
        memcpy(ph, peer6, 16);
        memcpy(ph + 16, us6, 16);
        ph[39] = 6;
        put16(ph + 34, (uint32_t)(hl + n));
        memset(p, 0, 40);
        p[0] = 0x60, p[6] = 6, p[7] = 64;
        put16(p + 4, (uint32_t)(hl + n));
        memcpy(p + 8, peer6, 16);
        memcpy(p + 24, us6, 16);
    } else {
        put32(ph, PEER);
        put32(ph + 4, US);
        ph[9] = 6;
        put16(ph + 10, (uint32_t)(hl + n));
        ip_hdr(p, PEER, US, 6, hl + n);
    }
    memcpy(ph + pl, t, hl + n);
    put16(t + 16, csum(ph, pl + hl + n, 0));
    if (write(tun, p, ip + hl + n) != (ssize_t)(ip + hl + n) && !tight)     /* (tight: lost on the way) */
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
    uint32_t junk[4];                   /* what our false SYN-ACKs acknowledged */
    int njunk;
};

static int lport, have6;
static int tried, came;                 /* connections with failures: begun, made */
static int made[2][2];                 /* connections: over IPv6, by the program */
static unsigned nin;
static unsigned long long nread, nheard;

/* the kernel's segments: their bytes right? */
static void hear(struct peer *c)
{
    uint8_t p[2048];
    struct pollfd pf = { tun, POLLIN, 0 };
    while (poll(&pf, 1, 0) > 0) {
        ssize_t n = read(tun, p, sizeof p);
        const uint8_t *t;
        size_t tl = tcp_of(p, n, &t);
        if (!tl)
            continue;
        if ((int)get16(t) != lport || (int)get16(t + 2) != c->port)
            continue;
        int to_junk = 0;                /* (its answer to a false SYN-ACK) */
        for (int i = 0; i < c->njunk; i++)
            to_junk |= (t[13] & F_RST) && get32(t + 4) == c->junk[i];
        if (to_junk)
            continue;
        if (t[13] & F_RST) {
            c->reset = 1;
            continue;
        }
        if (t[13] & F_SYN)
            continue;
        size_t hl = (size_t)(t[12] >> 4) * 4, dl = tl - hl;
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

static void round_made(int port, int nice)
{
    static uint8_t b[32768];
    struct peer c = { .port = port, .me = (uint32_t)rs | 1 };
    if (!nice && !rnd(3))
        c.me = 0u - rnd(20000);         /* (the numbers wrap on the way) */
    uint8_t so[12] = { 2, 4, 500 >> 8, 500 & 255, 1, 1, 4, 2, 1, 3, 3, 0 };
    so[11] = (uint8_t)rnd(5);
    size_t sl = nice ? 12 : 4 * rnd(4);
    int active = (int)rnd(2);           /* the program connects */
    six = have6 && rnd(2);
    made[six][active]++;
    int fd = socket(six ? AF_INET6 : AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    struct sockaddr_storage a;
    socklen_t l = (socklen_t)sa_of(&a, active, active ? port : 0);
    if (active ? connect(fd, (void *)&a, l) == 0 || errno != EINPROGRESS
               : bind(fd, (void *)&a, l) < 0 || listen(fd, 8) < 0 || getsockname(fd, (void *)&a, &l) < 0) {
        if (!tight)
            fail(active ? "connect" : "listen");
        close(fd);
        return;
    }
    if (!active) {
        lport = ntohs(six ? ((struct sockaddr_in6 *)&a)->sin6_port : ((struct sockaddr_in *)&a)->sin_port);
        out(port, lport, c.me - 1, 0, F_SYN, 0, 0, so, sl, 65535);
    }
    uint8_t p[2048];
    const uint8_t *t;
    struct pollfd pf = { tun, POLLIN, 0 };
    int up = 0;
    while (!up && poll(&pf, 1, 2000) > 0) {     /* its SYN, or SYN-ACK */
        ssize_t n = read(tun, p, sizeof p);
        if (tcp_of(p, n, &t) && (int)get16(t + 2) == port && (t[13] & F_SYN) && (t[13] & F_ACK ? !active : active)) {
            c.us = get32(t + 4) + 1, up = 1;
            lport = (int)get16(t);
        }
    }
    if (!up) {
        if (!tight)
            fail(active ? "a SYN" : "a SYN-ACK");
        close(fd);
        return;
    }
    if (active) {
        for (int i = nice ? 0 : (int)rnd(4); i > 0; i--) {      /* answers to something else: no connection by them */
            uint8_t o[64];
            uint32_t j = c.junk[c.njunk++] = c.us + 1 + rnd(100000);
            out(port, lport, (uint32_t)rs, j, rnd(2) ? F_SYN | F_ACK : rnd(2) ? F_ACK : F_RST | F_ACK, 0, 0, o,
                options(&c, o, 0), rnd(65536));
            hear(&c);
        }
        if (c.reset) {
            fail("reset by junk");
            close(fd);
            return;
        }
        int cross = nice ? 0 : (int)rnd(3);     /* its SYN crosses ours; what ends that: a SYN-ACK, or an ACK */
        if (cross)
            out(port, lport, c.me - 1, 0, F_SYN, 0, 0, so, sl, 65535);
        out(port, lport, cross == 2 ? c.me : c.me - 1, c.us, cross == 2 ? F_ACK : F_SYN | F_ACK, 0, 0, so,
            cross == 2 ? 0 : sl, 65535);
    } else {
        out(port, lport, c.me, c.us, F_ACK, 0, 0, so, 0, 65535);
    }
    pf.fd = fd;
    pf.events = active ? POLLOUT : POLLIN;
    int e = 0;
    socklen_t el = sizeof e;
    if (poll(&pf, 1, 2000) <= 0 || (active && (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) < 0 || e)) ||
        (c.fd = active ? fd : accept4(fd, 0, 0, SOCK_NONBLOCK)) < 0) {
        errno = e ? e : errno;
        if (!tight)
            fail(active ? "connected" : "accept");
        close(fd);
        return;
    }
    if (!active)
        close(fd);
    came += tight && !nice;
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

static void round_one(int port, int nice)
{
    if (tight && !nice)
        fail_one_in(tight), tried++;
    round_made(port, nice);
    if (tight && !nice && fail_one_in(0) < 0)
        fail("the failures' end");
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
    have6 = addr6("tz0") == 0;
    if (!have6)
        printf("tcpfuzztest: (no IPv6 address: errno %d)\n", errno);
    int can = fail_one_in(0) == 0;
    for (time_t start = time(0); time(0) < start + secs && !bad; n++) {
        tight = can && time(0) >= start + secs / 2 ? 3 + (int)rnd(rnd(2) ? 20 : 300) : 0;       /* (the second half) */
        round_one(20000 + n % 40000, 0);
        if (n % 20 == 19 && !bad)
            round_one(61000 + n / 20 % 4000, 1);
    }
    printf("tcpfuzztest: (%d connections, %u segments sent, %u heard; %llu KiB read, %llu sent to the end)\n", n, nout, nin,
           nread >> 10, nheard >> 10);
    printf("tcpfuzztest: (IPv4: %d to the program, %d by it; IPv6: %d, %d)\n", made[0][0], made[0][1], made[1][0], made[1][1]);
    if (can)
        printf("tcpfuzztest: (%d of them with allocations failing, %d of those made)\n", tried, came);
    check("streams get on", bad || nread > 20000);
    printf("tcpfuzztest: %s\n", bad ? "FAILED" : "ok");
    return bad;
}

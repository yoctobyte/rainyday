/* Rainyday: martian packets are dropped, and the loopback queue cannot
   loop (ticket 0022). Root (or root in a network namespace on Linux:
   unshare -rn).
   A TUN interface (10.77.0.1/24) is the wire: packets written to it
   arrive as from a host behind it. Delivered: one from 10.77.0.2.
   Dropped (the audit's H3): from one of our own addresses, from 127/8,
   from 0.0.0.0, from a multicast address, and one to 127.0.0.1. Then the
   audit's C6: a SYN from our address to itself, at a listener (the
   kernel answered itself for ever with the big lock held: the machine
   stopped): the program must go on, and the loopback must still work.
   Prints "martiantest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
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

static int bad;

static void fail(const char *what)
{
    printf("martiantest: FAIL %s (errno %d)\n", what, errno);
    bad = 1;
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

/* an IPv4 header for proto, len bytes after it, checksummed */
static void ip_hdr(uint8_t *p, uint32_t src, uint32_t dst, int proto, size_t len)
{
    memset(p, 0, 20);
    p[0] = 0x45;
    p[2] = (uint8_t)((20 + len) >> 8);
    p[3] = (uint8_t)(20 + len);
    p[8] = 64;
    p[9] = (uint8_t)proto;
    uint32_t s = htonl(src), d = htonl(dst);
    memcpy(p + 12, &s, 4);
    memcpy(p + 16, &d, 4);
    uint16_t c = csum(p, 20, 0);
    p[10] = (uint8_t)(c >> 8);
    p[11] = (uint8_t)c;
}

/* a UDP packet src -> dst:port with text, in through the TUN */
static void inject(int tun, uint32_t src, uint32_t dst, int port, const char *text)
{
    uint8_t p[128];
    size_t n = strlen(text);
    ip_hdr(p, src, dst, 17, 8 + n);
    uint8_t *u = p + 20;
    u[0] = 0x9c; u[1] = 0x40;           /* (from port 40000) */
    u[2] = (uint8_t)(port >> 8); u[3] = (uint8_t)port;
    u[4] = (uint8_t)((8 + n) >> 8); u[5] = (uint8_t)(8 + n);
    u[6] = u[7] = 0;                    /* (no checksum: allowed in IPv4) */
    memcpy(u + 8, text, n);
    if (write(tun, p, 28 + n) != (ssize_t)(28 + n))
        fail("write to the TUN");
}

static void nap(long ms)
{
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&t, 0);
}

/* every datagram waiting on s, joined by spaces */
static void drain(int s, char *out, size_t size)
{
    out[0] = 0;
    char b[64];
    ssize_t n;
    while ((n = recv(s, b, sizeof b - 1, MSG_DONTWAIT)) > 0) {
        b[n] = 0;
        if (strlen(out) + (size_t)n + 2 < size) {
            strcat(out, out[0] ? " " : "");
            strcat(out, b);
        }
    }
}

/* name up, with addr/mask if addr (the classic ioctls: no "ip" needed) */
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

static int udp_bound(uint32_t addr, int port)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(addr) };
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) < 0)
        fail("bind a UDP socket");
    return s;
}

#define US   0x0a4d0001u                /* 10.77.0.1 */
#define PEER 0x0a4d0002u                /* 10.77.0.2 */
#define LOOP 0x7f000001u

int main(void)
{
    int tun = open("/dev/net/tun", O_RDWR);
    if (tun < 0) {
        fail("/dev/net/tun");
        return 1;
    }
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "mt0");
    r.ifr_flags = IFF_TUN_ | IFF_NO_PI_;
    if (ioctl(tun, TUNSETIFF_, &r) < 0) {
        fail("TUNSETIFF");
        return 1;
    }
    if (if_up("lo", 0, 0) < 0 || if_up("mt0", 0x0a4d0001u, 0xffffff00u) < 0) {
        fail("the interfaces up");
        return 1;
    }
    nap(200);
    int any = udp_bound(0, 7001), lo = udp_bound(LOOP, 7002);

    inject(tun, PEER, US, 7001, "good");
    inject(tun, US, US, 7001, "own-source");
    inject(tun, LOOP, US, 7001, "loopback-source");
    inject(tun, 0, US, 7001, "zero-source");
    inject(tun, 0xe0000001u, US, 7001, "multicast-source");
    inject(tun, PEER, LOOP, 7002, "to-loopback");
    inject(tun, PEER, US, 7001, "good2");
    nap(300);
    char got[256], got_lo[256];
    drain(any, got, sizeof got);
    drain(lo, got_lo, sizeof got_lo);
    if (strcmp(got, "good good2") != 0) {
        printf("martiantest: delivered from the TUN: \"%s\"\n", got);
        fail("martians delivered (or the good ones not)");
    }
    if (got_lo[0]) {
        printf("martiantest: delivered to 127.0.0.1 from the TUN: \"%s\"\n", got_lo);
        fail("a packet to 127.0.0.1 from an interface delivered");
    }

    /* C6: a SYN from 10.77.0.1:5000 to itself, a listener there */
    int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(5000), .sin_addr.s_addr = htonl(US) };
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (l < 0 || bind(l, (struct sockaddr *)&a, sizeof a) || listen(l, 8))
        fail("listen");
    int raw = socket(AF_INET, SOCK_RAW, IPPROTO_RAW);
    if (raw < 0)
        fail("raw socket");
    uint8_t pk[40];
    ip_hdr(pk, US, US, 6, 20);
    uint8_t *t = pk + 20;
    memset(t, 0, 20);
    t[0] = 0x13; t[1] = 0x88; t[2] = 0x13; t[3] = 0x88;   /* 5000 -> 5000 */
    t[4] = 0x11; t[5] = 0x22; t[6] = 0x33; t[7] = 0x44;
    t[12] = 0x50; t[13] = 0x02; t[14] = 0xff; t[15] = 0xff;  /* SYN */
    uint8_t ph[32];
    memcpy(ph, pk + 12, 8);
    ph[8] = 0; ph[9] = 6; ph[10] = 0; ph[11] = 20;
    memcpy(ph + 12, t, 20);
    uint16_t c = csum(ph, 32, 0);
    t[16] = (uint8_t)(c >> 8);
    t[17] = (uint8_t)c;
    if (sendto(raw, pk, 40, 0, (struct sockaddr *)&a, sizeof a) != 40)
        fail("send the self-addressed SYN");
    nap(1500);                          /* (the old kernel never came back from that) */

    /* the loopback still carries traffic */
    int lo2 = udp_bound(LOOP, 7003), tx = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(7003), .sin_addr.s_addr = htonl(LOOP) };
    if (sendto(tx, "alive", 5, 0, (struct sockaddr *)&to, sizeof to) != 5)
        fail("send over the loopback");
    nap(100);
    drain(lo2, got, sizeof got);
    if (strcmp(got, "alive") != 0)
        fail("the loopback after the self-addressed SYN");
    /* broadcast only with SO_BROADCAST, as Linux (the second audit's low list) */
    struct sockaddr_in bc = { .sin_family = AF_INET, .sin_port = htons(7004), .sin_addr.s_addr = htonl(0x0A4D00FF) };
    if (sendto(tx, "b", 1, 0, (struct sockaddr *)&bc, sizeof bc) != -1 || errno != EACCES)
        fail("a directed broadcast without SO_BROADCAST refused");
    bc.sin_addr.s_addr = htonl(0xFFFFFFFF);
    if (sendto(tx, "b", 1, 0, (struct sockaddr *)&bc, sizeof bc) != -1 || errno != EACCES)
        fail("255.255.255.255 without SO_BROADCAST refused");
    one = 1;
    socklen_t ol = sizeof one;
    if (setsockopt(tx, SOL_SOCKET, SO_BROADCAST, &one, sizeof one) != 0 ||
        getsockopt(tx, SOL_SOCKET, SO_BROADCAST, &one, &ol) != 0 || !one)
        fail("SO_BROADCAST set");
    bc.sin_addr.s_addr = htonl(0x0A4D00FF);
    if (sendto(tx, "b", 1, 0, (struct sockaddr *)&bc, sizeof bc) != 1)
        fail("a directed broadcast with SO_BROADCAST");
    if (bad)
        return 1;
    printf("martiantest: ok\n");
    return 0;
}

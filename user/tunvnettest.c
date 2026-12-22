/* Rainyday: TUN flags that VPNs pass. OpenVPN asks for IFF_ONE_QUEUE
   (ignored), and wireguard-go and tailscaled ask for IFF_VNET_HDR: a
   virtio_net_hdr before each packet (10 bytes, TUNSETVNETHDRSZ for
   more), all zero because no offload is offered. Before this, TUNSETIFF
   said EINVAL to all three VPNs. A UDP datagram sent out of the
   interface is read with the header; one written with the header is
   received by a socket; a header asking for GSO or a checksum is EINVAL
   until TUNSETOFFLOAD takes CSUM and TSO4 (wireguard-go needs them once
   it has the header; UDP's USO is refused, as it then goes without).
   Then a UDP datagram with its checksum left to do arrives, and a
   coalesced TCP/IPv4 packet is cut in gso_size segments (to a closed
   port: a reset for each). Needs root (CAP_NET_ADMIN). Prints
   "tunvnettest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#define IFF_TUN_       0x0001
#define IFF_NO_PI_     0x1000
#define IFF_ONE_QUEUE_ 0x2000
#define IFF_VNET_HDR_  0x4000
#define TUNSETIFF_       _IOW('T', 202, int)
#define TUNGETFEATURES_  _IOR('T', 207, unsigned int)
#define TUNSETOFFLOAD_   _IOW('T', 208, unsigned int)
#define TUNGETVNETHDRSZ_ _IOR('T', 215, int)
#define TUNSETVNETHDRSZ_ _IOW('T', 216, int)

static int bad;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("tunvnettest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

static uint16_t csum(const uint8_t *p, int n)
{
    uint32_t s = 0;
    for (int i = 0; i < n; i += 2)
        s += (uint32_t)(p[i] << 8 | p[i + 1]);
    while (s >> 16)
        s = (s & 0xffff) + (s >> 16);
    return (uint16_t)~s;
}

static int up(const char *name, uint32_t addr)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strncpy(r.ifr_name, name, IFNAMSIZ - 1);
    struct sockaddr_in *a = (struct sockaddr_in *)&r.ifr_addr;
    a->sin_family = AF_INET;
    a->sin_addr.s_addr = htonl(addr);
    if (ioctl(s, SIOCSIFADDR, &r) < 0)
        return -1;
    a->sin_addr.s_addr = htonl(0xffffff00);
    if (ioctl(s, SIOCSIFNETMASK, &r) < 0 || ioctl(s, SIOCGIFFLAGS, &r) < 0)
        return -1;
    r.ifr_flags |= IFF_UP;
    int e = ioctl(s, SIOCSIFFLAGS, &r);
    close(s);
    return e;
}

int main(void)
{
    int fd = open("/dev/net/tun", O_RDWR);
    unsigned feat = 0;
    CHECK(fd >= 0 && ioctl(fd, TUNGETFEATURES_, &feat) == 0 && (feat & IFF_VNET_HDR_) && (feat & IFF_ONE_QUEUE_),
          "features %#x", feat);
    int sz = 0;
    CHECK(ioctl(fd, TUNGETVNETHDRSZ_, &sz) == 0 && sz == 10, "vnet header size %d", sz);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "vpn0");
    r.ifr_flags = IFF_TUN_ | IFF_NO_PI_ | IFF_VNET_HDR_ | IFF_ONE_QUEUE_;
    CHECK(ioctl(fd, TUNSETIFF_, &r) == 0, "TUNSETIFF with IFF_VNET_HDR | IFF_ONE_QUEUE");
    CHECK(ioctl(fd, TUNSETOFFLOAD_, 0x27UL) == -1 && errno == EINVAL && ioctl(fd, TUNSETOFFLOAD_, 0UL) == 0, "TUNSETOFFLOAD with USO");
    CHECK(up("vpn0", 0x0a4d0001) == 0, "vpn0 up as 10.77.0.1/24");

    /* out of the interface: the header, then the packet */
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(4000), .sin_addr.s_addr = htonl(0x0a4d0002) };
    uint8_t p[2048];
    for (int i = 0; i < 2; i++) {
        if (i == 1)
            CHECK(ioctl(fd, TUNSETVNETHDRSZ_, &(int){ 12 }) == 0, "TUNSETVNETHDRSZ 12");
        int h = i ? 12 : 10;
        CHECK(sendto(u, "ping", 4, 0, (void *)&to, sizeof to) == 4, "send out of vpn0");
        struct pollfd pf = { fd, POLLIN, 0 };
        ssize_t n = 0;
        do                                      /* (skip what else the stack sends: not UDP to .2) */
            n = poll(&pf, 1, 2000) == 1 ? read(fd, p, sizeof p) : -1;
        while (n > h + 20 && !(p[h + 9] == 17 && p[h + 19] == 2));
        int zero = 1;
        for (int k = 0; k < h && n > h; k++)
            zero &= p[k] == 0;
        CHECK(n == h + 20 + 8 + 4 && zero && p[h] == 0x45 && !memcmp(p + h + 28, "ping", 4),
              "the packet read with a %d-byte header (%zd)", h, n);
    }
    ioctl(fd, TUNSETVNETHDRSZ_, &(int){ 10 });

    /* a VPN's MTU (tailscale's 1280): reported, and a SYN out of it offers 1240 */
    int cs = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq m;
    memset(&m, 0, sizeof m);
    strcpy(m.ifr_name, "vpn0");
    m.ifr_mtu = 1280;
    CHECK(ioctl(cs, SIOCSIFMTU, &m) == 0, "SIOCSIFMTU 1280");
    m.ifr_mtu = 0;
    CHECK(ioctl(cs, SIOCGIFMTU, &m) == 0 && m.ifr_mtu == 1280, "SIOCGIFMTU (%d)", m.ifr_mtu);
    m.ifr_mtu = 9000;
    CHECK(ioctl(cs, SIOCSIFMTU, &m) == -1 && errno == EINVAL, "an MTU over 1500");
    int tc = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    struct sockaddr_in tt = { .sin_family = AF_INET, .sin_port = htons(80), .sin_addr.s_addr = htonl(0x0a4d0002) };
    connect(tc, (void *)&tt, sizeof tt);
    int mss = -1;
    for (int k = 0; k < 5 && mss < 0; k++) {
        struct pollfd pf = { fd, POLLIN, 0 };
        ssize_t n = poll(&pf, 1, 2000) == 1 ? read(fd, p, sizeof p) : -1;
        uint8_t *th = p + 10 + 20;
        if (n >= 10 + 44 && p[10 + 9] == 6 && (th[13] & 0x02) && th[20] == 2)
            mss = th[22] << 8 | th[23];
    }
    CHECK(mss == 1240, "the SYN's MSS on a 1280 MTU (%d)", mss);
    close(tc);
    char big[1300] = { 0 };
    CHECK(sendto(u, big, sizeof big, 0, (void *)&to, sizeof to) == sizeof big, "a datagram over the MTU: sent (fragmented, as Linux)");
    struct pollfd pq = { fd, POLLIN, 0 };
    ssize_t nb = 0;
    int frags = 0;
    while (poll(&pq, 1, 300) == 1 && (nb = read(fd, p, sizeof p)) > 0) {
        CHECK(nb <= 10 + 1280, "a %zd-byte packet out of a 1280 MTU", nb - 10);
        frags += nb > 10 + 20 && p[10 + 9] == 17 && ((p[10 + 6] & 0x20) || (p[10 + 6] & 0x1F) || p[10 + 7]);
    }
    CHECK(frags == 2, "in two fragments (%d)", frags);

    /* into the interface: a UDP datagram to 10.77.0.1:4001, from .2 */
    int rx = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in me = { .sin_family = AF_INET, .sin_port = htons(4001), .sin_addr.s_addr = htonl(0x0a4d0001) };
    CHECK(bind(rx, (void *)&me, sizeof me) == 0, "bind");
    uint8_t w[10 + 20 + 8 + 4];
    memset(w, 0, sizeof w);
    uint8_t *ip = w + 10;
    ip[0] = 0x45; ip[3] = sizeof w - 10; ip[8] = 64; ip[9] = 17;
    ip[12] = 10; ip[13] = 77; ip[14] = 0; ip[15] = 2;
    ip[16] = 10; ip[17] = 77; ip[18] = 0; ip[19] = 1;
    uint16_t c = csum(ip, 20);
    ip[10] = (uint8_t)(c >> 8); ip[11] = (uint8_t)c;
    ip[20] = 0x0f; ip[21] = 0xa0;       /* from port 4000 */
    ip[22] = 0x0f; ip[23] = 0xa1;       /* to 4001 */
    ip[25] = 12;                        /* UDP length; checksum 0: none */
    memcpy(ip + 28, "pong", 4);
    CHECK(write(fd, w, sizeof w) == (ssize_t)sizeof w, "write with the header");
    char got[8] = { 0 };
    struct pollfd pr = { rx, POLLIN, 0 };
    CHECK(poll(&pr, 1, 2000) == 1 && recv(rx, got, sizeof got, 0) == 4 && !memcmp(got, "pong", 4), "received through vpn0");
    w[1] = 1;                           /* gso_type TCPV4 */
    CHECK(write(fd, w, sizeof w) == -1 && errno == EINVAL, "a header asking for GSO");
    w[1] = 0;
    w[0] = 1;                           /* VIRTIO_NET_HDR_F_NEEDS_CSUM */
    CHECK(write(fd, w, sizeof w) == -1 && errno == EINVAL, "a header asking for a checksum");

    /* offloads taken: the checksum left to do */
    CHECK(ioctl(fd, TUNSETOFFLOAD_, 0x07UL) == 0, "TUNSETOFFLOAD CSUM | TSO4 | TSO6");
    w[0] = 1;
    w[6] = 20; w[8] = 6;                /* csum_start: the UDP header; csum_offset: its checksum */
    uint32_t ps = (10 << 8 | 77) + 2 + (10 << 8 | 77) + 1 + 17 + 12;
    ps = (ps & 0xffff) + (ps >> 16);
    ip[26] = (uint8_t)(ps >> 8); ip[27] = (uint8_t)ps;  /* the pseudo-header's sum, as a sender leaves it */
    memcpy(ip + 28, "csum", 4);
    CHECK(write(fd, w, sizeof w) == (ssize_t)sizeof w, "a write with NEEDS_CSUM");
    memset(got, 0, sizeof got);
    CHECK(poll(&pr, 1, 2000) == 1 && recv(rx, got, sizeof got, 0) == 4 && !memcmp(got, "csum", 4), "the checksummed datagram received");

    /* a coalesced TCP packet: 3000 bytes in segments of 1000, to port 9 (closed) */
    static uint8_t g[10 + 40 + 3000];
    memset(g, 0, sizeof g);
    g[0] = 1; g[1] = 1;                 /* NEEDS_CSUM, GSO_TCPV4 */
    g[2] = 40; g[4] = 1000 & 0xff; g[5] = 1000 >> 8; g[6] = 20; g[8] = 16;
    uint8_t *q = g + 10;
    q[0] = 0x45; q[2] = (sizeof g - 10) >> 8; q[3] = (sizeof g - 10) & 0xff; q[8] = 64; q[9] = 6;
    memcpy(q + 12, ip + 12, 8);
    q[20] = 0x30; q[21] = 0x39; q[22] = 0; q[23] = 9;
    q[24] = 0; q[25] = 1; q[26] = 0; q[27] = 0;   /* seq 65536 */
    q[32] = 5 << 4; q[33] = 0x08; q[34] = 0xff; q[35] = 0xff;   /* PSH only: no ACK */
    CHECK(write(fd, g, sizeof g) == (ssize_t)sizeof g, "a GSO write");
    int rsts = 0;
    unsigned acks = 0;
    for (;;) {
        struct pollfd pf = { fd, POLLIN, 0 };
        ssize_t n = poll(&pf, 1, 1000) == 1 ? read(fd, p, sizeof p) : -1;
        if (n < 0)
            break;
        uint8_t *t = p + 10 + 20;
        if (n >= 10 + 40 && p[10 + 9] == 6 && (t[13] & 0x04)) {
            rsts++;
            acks |= 1u << (((unsigned)(t[8] << 24 | t[9] << 16 | t[10] << 8 | t[11]) - 65536) / 1000);
        }
    }
    CHECK(rsts == 3 && acks == (1u << 1 | 1u << 2 | 1u << 3), "a reset for each of 3 segments (%d, acks %#x)", rsts, acks);

    if (!bad)
        printf("tunvnettest: ok\n");
    return bad;
}

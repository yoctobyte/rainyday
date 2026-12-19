/* Rainyday: TUN flags that VPNs pass. OpenVPN asks for IFF_ONE_QUEUE
   (ignored), and wireguard-go and tailscaled ask for IFF_VNET_HDR: a
   virtio_net_hdr before each packet (10 bytes, TUNSETVNETHDRSZ for
   more), all zero because no offload is offered. Before this, TUNSETIFF
   said EINVAL to all three VPNs. A UDP datagram sent out of the
   interface is read with the header; one written with the header is
   received by a socket; a header asking for GSO or checksum offload is
   EINVAL; TUNSETOFFLOAD with offloads is EINVAL (wireguard-go then goes
   without). Needs root (CAP_NET_ADMIN). Prints "tunvnettest: ok". */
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
#define TUNSETIFF_       0x400454caUL
#define TUNGETFEATURES_  0x800454cfUL
#define TUNSETOFFLOAD_   0x400454d0UL
#define TUNGETVNETHDRSZ_ 0x800454d7UL
#define TUNSETVNETHDRSZ_ 0x400454d8UL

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
    CHECK(ioctl(fd, TUNSETOFFLOAD_, 0x1UL) == -1 && errno == EINVAL && ioctl(fd, TUNSETOFFLOAD_, 0UL) == 0, "TUNSETOFFLOAD");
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

    if (!bad)
        printf("tunvnettest: ok\n");
    return bad;
}

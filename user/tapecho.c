/* tapecho: the far end of a TAP or TUN interface, for tools/tuntest.sh.
 *   tapecho tap|tun PEER-IP [NAME]
 * Makes the interface (a TAP without packet information, a TUN with
 * Linux's 4-byte struct tun_pi before each packet), prints
 * "tapecho: NAME ready", then is the host PEER-IP behind it: it answers
 * ARP requests for that address (TAP) and ICMP echo requests to it, and
 * counts what it read. SIGUSR1 turns the interface's link (its carrier,
 * TUNSETCARRIER) off, and on again the next time.
 * Plain POSIX and Linux's <linux/if_tun.h> ABI. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <arpa/inet.h>

#define IFF_TUN_   0x0001
#define IFF_TAP_   0x0002
#define IFF_NO_PI_ 0x1000
#define TUNSETIFF_ 0x400454caUL
#define TUNSETCARRIER_ 0x400454e2UL

static const uint8_t peer_mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x99 };

static uint16_t csum(const uint8_t *p, size_t n)
{
    uint32_t s = 0;
    for (; n > 1; p += 2, n -= 2)
        s += (uint32_t)(p[0] << 8 | p[1]);
    if (n)
        s += (uint32_t)p[0] << 8;
    while (s >> 16)
        s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)~s;
}

/* an IPv4 packet to peer: an echo request becomes its reply, in place;
   1 when there is one to send */
static int echo(uint8_t *ip, size_t n, uint32_t peer)
{
    if (n < 20 || (ip[0] >> 4) != 4)
        return 0;
    size_t hl = (size_t)(ip[0] & 15) * 4, total = (size_t)(ip[2] << 8 | ip[3]);
    if (hl < 20 || total > n || total < hl + 8 || ip[9] != 1 || memcmp(ip + 16, &peer, 4) != 0)
        return 0;
    uint8_t *icmp = ip + hl;
    if (icmp[0] != 8 || csum(icmp, total - hl) != 0)
        return 0;
    uint8_t t[4];
    memcpy(t, ip + 12, 4);
    memcpy(ip + 12, ip + 16, 4);
    memcpy(ip + 16, t, 4);
    ip[8] = 64;
    ip[10] = ip[11] = 0;
    uint16_t s = csum(ip, hl);
    ip[10] = (uint8_t)(s >> 8);
    ip[11] = (uint8_t)s;
    icmp[0] = 0;
    icmp[2] = icmp[3] = 0;
    s = csum(icmp, total - hl);
    icmp[2] = (uint8_t)(s >> 8);
    icmp[3] = (uint8_t)s;
    return 1;
}

static int tunfd = -1, carrier = 1;

static void flip(int sig)               /* SIGUSR1: the link off, or on again */
{
    (void)sig;
    carrier = !carrier;
    if (ioctl(tunfd, TUNSETCARRIER_, &carrier) < 0)
        carrier = !carrier;
    (void)!write(1, carrier ? "tapecho: carrier 1\n" : "tapecho: carrier 0\n", 19);
}

int main(int argc, char **argv)
{
    if (argc < 3 || (strcmp(argv[1], "tap") != 0 && strcmp(argv[1], "tun") != 0)) {
        fprintf(stderr, "usage: tapecho tap|tun PEER-IP [NAME]\n");
        return 2;
    }
    int tap = strcmp(argv[1], "tap") == 0;
    uint32_t peer;
    if (inet_pton(AF_INET, argv[2], &peer) != 1) {
        fprintf(stderr, "tapecho: bad address %s\n", argv[2]);
        return 2;
    }
    int fd = open("/dev/net/tun", O_RDWR);
    if (fd < 0) {
        perror("tapecho: /dev/net/tun");
        return 1;
    }
    struct ifreq r;
    memset(&r, 0, sizeof r);
    if (argc > 3)
        strncpy(r.ifr_name, argv[3], IFNAMSIZ - 1);
    r.ifr_flags = (short)(tap ? IFF_TAP_ | IFF_NO_PI_ : IFF_TUN_);
    if (ioctl(fd, TUNSETIFF_, &r) < 0) {
        perror("tapecho: TUNSETIFF");
        return 1;
    }
    tunfd = fd;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = flip;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGUSR1, &sa, 0);
    printf("tapecho: %s ready\n", r.ifr_name);
    fflush(stdout);
    uint8_t buf[2048];
    long frames = 0, replies = 0;
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0) {
            perror("tapecho: read");
            return 1;
        }
        frames++;
        size_t len = (size_t)n;
        if (!tap) {                     /* struct tun_pi: flags, then the protocol */
            if (len < 4 || buf[2] != 0x08 || buf[3] != 0x00)
                continue;
            if (echo(buf + 4, len - 4, peer) && write(fd, buf, len) == n)
                replies++;
        } else if (len >= 42 && buf[12] == 0x08 && buf[13] == 0x06) {
            uint8_t *a = buf + 14;      /* ARP: a request for peer gets peer_mac */
            if (a[6] != 0 || a[7] != 1 || memcmp(a + 24, &peer, 4) != 0)
                continue;
            a[7] = 2;
            memcpy(a + 18, a + 8, 10);  /* the asker becomes the target */
            memcpy(a + 8, peer_mac, 6);
            memcpy(a + 14, &peer, 4);
            memcpy(buf, a + 18, 6);
            memcpy(buf + 6, peer_mac, 6);
            if (write(fd, buf, 42) == 42)
                replies++;
        } else if (len >= 34 && buf[12] == 0x08 && buf[13] == 0x00 && echo(buf + 14, len - 14, peer)) {
            uint8_t t[6];
            memcpy(t, buf, 6);
            memcpy(buf, buf + 6, 6);
            memcpy(buf + 6, t, 6);
            if (write(fd, buf, len) == n)
                replies++;
        }
        if (frames % 4 == 0)
            printf("tapecho: %s read %ld, answered %ld\n", r.ifr_name, frames, replies), fflush(stdout);
    }
}

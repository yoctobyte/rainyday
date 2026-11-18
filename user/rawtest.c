/* Rainyday: packet sockets, raw IP sockets and socket filters. Run as root on
   a system with eth0 (Rainyday under QEMU's user network):
   an ARP request sent from an AF_PACKET SOCK_RAW socket and the gateway's
   reply read from another, with its sockaddr_ll; an ETH_P_ALL socket that
   sees the frames sent, behind a BPF filter that passes only ARP; a bad
   filter refused; PACKET_AUXDATA; a raw UDP socket's copy of a datagram
   (IP header and all); a datagram written whole through IPPROTO_RAW and
   read from an ordinary UDP socket; none of it for an ordinary user.
   Loopback as Linux boots it: lo down, without an address, until it is
   brought up (when it is still down at the start, as on a fresh Rainyday).
   Prints "rawtest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <linux/filter.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <netinet/udp.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("rawtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int readable(int fd, int ms)
{
    struct pollfd p = { .fd = fd, .events = POLLIN };
    return poll(&p, 1, ms) == 1;
}

/* an ARP request for 10.0.2.2 from us, 10.0.2.15 */
static size_t arp_request(uint8_t *f, const uint8_t *mac)
{
    memset(f, 0xFF, 6);
    memcpy(f + 6, mac, 6);
    f[12] = 0x08; f[13] = 0x06;
    uint8_t *a = f + 14;
    a[0] = 0; a[1] = 1;                 /* Ethernet */
    a[2] = 0x08; a[3] = 0x00;           /* IPv4 */
    a[4] = 6; a[5] = 4;
    a[6] = 0; a[7] = 1;                 /* request */
    memcpy(a + 8, mac, 6);
    uint8_t me[4] = { 10, 0, 2, 15 }, gw[4] = { 10, 0, 2, 2 };
    memcpy(a + 14, me, 4);
    memset(a + 18, 0, 6);
    memcpy(a + 24, gw, 4);
    return 14 + 28;
}

int main(void)
{
    int ifindex = (int)if_nametoindex("eth0");
    check("eth0", ifindex > 0);
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    strcpy(ifr.ifr_name, "eth0");
    int ctl = socket(AF_INET, SOCK_DGRAM, 0);
    check("SIOCGIFHWADDR", ioctl(ctl, SIOCGIFHWADDR, &ifr) == 0);
    uint8_t mac[6];
    memcpy(mac, ifr.ifr_hwaddr.sa_data, 6);

    /* lo: down at boot; up, it has 127.0.0.1 */
    struct ifreq lo;
    memset(&lo, 0, sizeof lo);
    strcpy(lo.ifr_name, "lo");
    check("lo flags", ioctl(ctl, SIOCGIFFLAGS, &lo) == 0 && (lo.ifr_flags & IFF_LOOPBACK));
    if (!(lo.ifr_flags & IFF_UP)) {
        struct sockaddr_in l = { .sin_family = AF_INET, .sin_port = htons(5555),
                                 .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
        int t = socket(AF_INET, SOCK_DGRAM, 0);
        check("lo down: no 127.0.0.1 to bind", bind(t, (struct sockaddr *)&l, sizeof l) == -1 &&
                                               errno == EADDRNOTAVAIL);
        check("lo down: unreachable", sendto(t, "x", 1, 0, (struct sockaddr *)&l, sizeof l) == -1 &&
                                      errno == ENETUNREACH);
        close(t);
        lo.ifr_flags |= IFF_UP;
        check("lo up", ioctl(ctl, SIOCSIFFLAGS, &lo) == 0);
        check("lo is up", ioctl(ctl, SIOCGIFFLAGS, &lo) == 0 && (lo.ifr_flags & IFF_UP));
        check("lo has 127.0.0.1", ioctl(ctl, SIOCGIFADDR, &lo) == 0 &&
              ((struct sockaddr_in *)&lo.ifr_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    }

    /* ETH_P_ALL, filtered to ARP: sees our own request go out */
    int all = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    check("ETH_P_ALL socket", all >= 0);
    struct sock_filter arp_only[] = {
        BPF_STMT(BPF_LD | BPF_H | BPF_ABS, 12),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, ETH_P_ARP, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, 0xFFFF),
        BPF_STMT(BPF_RET | BPF_K, 0),
    };
    struct sock_fprog prog = { 4, arp_only };
    check("attach filter", setsockopt(all, SOL_SOCKET, SO_ATTACH_FILTER, &prog, sizeof prog) == 0);
    struct sock_filter wild[] = {
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 1, 5, 0),
        BPF_STMT(BPF_RET | BPF_K, 0),
    };
    struct sock_fprog badprog = { 2, wild };
    check("bad filter refused",
          setsockopt(all, SOL_SOCKET, SO_ATTACH_FILTER, &badprog, sizeof badprog) == -1 &&
          errno == EINVAL);

    /* the ARP socket: bound to eth0 */
    int arp = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ARP));
    check("ETH_P_ARP socket", arp >= 0);
    struct sockaddr_ll sll;
    memset(&sll, 0, sizeof sll);
    sll.sll_family = AF_PACKET;
    sll.sll_protocol = htons(ETH_P_ARP);
    sll.sll_ifindex = ifindex;
    check("bind", bind(arp, (struct sockaddr *)&sll, sizeof sll) == 0);
    int one = 1;
    check("PACKET_AUXDATA", setsockopt(arp, SOL_PACKET, PACKET_AUXDATA, &one, sizeof one) == 0);
    socklen_t sl = sizeof sll;
    check("getsockname", getsockname(arp, (struct sockaddr *)&sll, &sl) == 0 &&
                         sll.sll_ifindex == ifindex && sll.sll_halen == 6 &&
                         memcmp(sll.sll_addr, mac, 6) == 0);

    uint8_t f[1600];
    size_t n = arp_request(f, mac);
    check("send ARP", send(arp, f, n, 0) == (ssize_t)n);

    /* the reply, with where it came from and its auxdata */
    int got_reply = 0;
    for (int tries = 0; tries < 5 && !got_reply && readable(arp, 1000); tries++) {
        struct sockaddr_ll from;
        char ctrl[64];
        struct iovec iov = { f, sizeof f };
        struct msghdr m = { .msg_name = &from, .msg_namelen = sizeof from, .msg_iov = &iov,
                            .msg_iovlen = 1, .msg_control = ctrl, .msg_controllen = sizeof ctrl };
        ssize_t k = recvmsg(arp, &m, 0);
        if (k < 42 || f[21] != 2)       /* not a reply */
            continue;
        got_reply = 1;
        check("reply is for us", memcmp(f, mac, 6) == 0 && memcmp(f + 28, "\x0a\x00\x02\x02", 4) == 0);
        check("sockaddr_ll", m.msg_namelen == 18 && from.sll_family == AF_PACKET &&
                             from.sll_protocol == htons(ETH_P_ARP) && from.sll_ifindex == ifindex &&
                             from.sll_pkttype == PACKET_HOST && from.sll_halen == 6 &&
                             memcmp(from.sll_addr, f + 6, 6) == 0);
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        check("auxdata", c && c->cmsg_level == SOL_PACKET && c->cmsg_type == PACKET_AUXDATA &&
                         ((struct tpacket_auxdata *)CMSG_DATA(c))->tp_len == (unsigned)k);
    }
    check("ARP reply", got_reply);

    /* ETH_P_ALL saw the request go out, and nothing that is not ARP */
    int out = 0, other = 0;
    while (readable(all, 100)) {
        struct sockaddr_ll from;
        socklen_t fl = sizeof from;
        ssize_t k = recvfrom(all, f, sizeof f, 0, (struct sockaddr *)&from, &fl);
        if (k < 14)
            break;
        if (f[12] != 0x08 || f[13] != 0x06)
            other = 1;
        if (from.sll_pkttype == PACKET_OUTGOING && f[21] == 1)
            out = 1;
    }
    check("ETH_P_ALL saw our request", out);
    check("the filter passed only ARP", !other);

    /* SOCK_DGRAM: sent behind a header the kernel makes */
    int dg = socket(AF_PACKET, SOCK_DGRAM, htons(ETH_P_ARP));
    memset(&sll, 0, sizeof sll);
    sll.sll_family = AF_PACKET;
    sll.sll_protocol = htons(ETH_P_ARP);
    sll.sll_ifindex = ifindex;
    sll.sll_halen = 6;
    memset(sll.sll_addr, 0xFF, 6);
    arp_request(f, mac);
    check("SOCK_DGRAM sendto", sendto(dg, f + 14, 28, 0, (struct sockaddr *)&sll, sizeof sll) == 28);
    int dgr = 0;
    for (int tries = 0; tries < 5 && !dgr && readable(dg, 1000); tries++) {
        ssize_t k = recv(dg, f, sizeof f, 0);
        dgr = k >= 28 && f[7] == 2;     /* an ARP reply, without its Ethernet header */
    }
    check("SOCK_DGRAM reply", dgr);

    /* raw IP: a copy of a UDP datagram to ourselves */
    int raw = socket(AF_INET, SOCK_RAW, IPPROTO_UDP);
    check("raw UDP socket", raw >= 0);
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in sin = { .sin_family = AF_INET, .sin_port = htons(4321),
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    check("udp bind", bind(u, (struct sockaddr *)&sin, sizeof sin) == 0);
    check("udp send", sendto(u, "hello", 5, 0, (struct sockaddr *)&sin, sizeof sin) == 5);
    ssize_t k = readable(raw, 1000) ? recv(raw, f, sizeof f, 0) : -1;
    struct iphdr *ip = (struct iphdr *)f;
    check("raw copy", k == 20 + 8 + 5 && ip->protocol == IPPROTO_UDP &&
                      ip->saddr == htonl(INADDR_LOOPBACK) && memcmp(f + 28, "hello", 5) == 0);
    char buf[16];
    check("udp gets it too", recv(u, buf, sizeof buf, 0) == 5);

    /* IPPROTO_RAW: a whole packet; the kernel fills in length, checksum, id */
    int rw = socket(AF_INET, SOCK_RAW, IPPROTO_RAW);
    check("IPPROTO_RAW socket", rw >= 0);
    memset(f, 0, 40);
    ip->version = 4;
    ip->ihl = 5;
    ip->ttl = 64;
    ip->protocol = IPPROTO_UDP;
    ip->daddr = htonl(INADDR_LOOPBACK);
    struct udphdr *uh = (struct udphdr *)(f + 20);
    uh->source = htons(999);
    uh->dest = htons(4321);
    uh->len = htons(8 + 3);
    memcpy(f + 28, "raw", 3);
    check("hdrincl send", sendto(rw, f, 31, 0, (struct sockaddr *)&sin, sizeof sin) == 31);
    struct sockaddr_in src;
    socklen_t srcl = sizeof src;
    memset(buf, 0, sizeof buf);
    k = readable(u, 1000) ? recvfrom(u, buf, sizeof buf, 0, (struct sockaddr *)&src, &srcl) : -1;
    check("hdrincl received", k == 3 && memcmp(buf, "raw", 3) == 0 && ntohs(src.sin_port) == 999);
    int v = 0;
    socklen_t vl = sizeof v;
    check("IP_HDRINCL reads 1", getsockopt(rw, IPPROTO_IP, IP_HDRINCL, &v, &vl) == 0 && v == 1);

    /* not for an ordinary user */
    pid_t c = fork();
    if (c == 0) {
        if (setuid(1000) < 0)
            _exit(2);
        if (socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL)) != -1 || errno != EPERM)
            _exit(3);
        if (socket(AF_INET, SOCK_RAW, IPPROTO_UDP) != -1 || errno != EPERM)
            _exit(4);
        _exit(0);
    }
    int st;
    waitpid(c, &st, 0);
    check("root only", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    if (!bad)
        printf("rawtest: ok\n");
    return bad;
}

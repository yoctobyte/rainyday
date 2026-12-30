/* Rainyday: packet sockets' receive ring (ticket 0205), as libpcap uses
   it: TPACKET_V2, PACKET_RX_RING, its memory mapped. Frames written to a
   TAP interface come out in the slots, in order, with length, snapped
   length, offsets, the sender's address and a time; poll says so until
   the last is given back; a full ring drops and counts
   (PACKET_STATISTICS); a filter cuts; PACKET_RESERVE leaves room before
   the frame; bad ring sizes and unknown options refused; the mapping
   outlives the socket; SO_LOCK_FILTER locks the filter. As root, on Linux too. Prints "packettest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/filter.h>
#include <linux/if_packet.h>
#include <linux/if_tun.h>
#include <net/if.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define TYPE 0x88B5                     /* (for local experiments: nobody else sends it) */
#define SLOTS 8
#define SLOT 2048

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("packettest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int tap(int *index)
{
    int fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK), u = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "pkt0");
    r.ifr_flags = IFF_TAP | IFF_NO_PI;
    if (fd < 0 || ioctl(fd, TUNSETIFF, &r) < 0)
        return -1;
    r.ifr_flags = IFF_UP;
    if (ioctl(u, SIOCSIFFLAGS, &r) < 0)
        return -1;
    *index = (int)if_nametoindex("pkt0");
    close(u);
    return fd;
}

static int opened(int type, int index)
{
    int s = socket(AF_PACKET, type, 0);
    struct sockaddr_ll a = { .sll_family = AF_PACKET, .sll_protocol = htons(TYPE), .sll_ifindex = index };
    int v = TPACKET_V2;
    if (s < 0 || setsockopt(s, SOL_PACKET, PACKET_VERSION, &v, sizeof v) < 0 || bind(s, (void *)&a, sizeof a) < 0)
        return -1;
    return s;
}

static int ring(int s, unsigned block, unsigned blocks, unsigned slot, unsigned slots)
{
    struct tpacket_req q = { block, blocks, slot, slots };
    return setsockopt(s, SOL_PACKET, PACKET_RX_RING, &q, sizeof q);
}

static void frame(int t, int k, size_t n)
{
    uint8_t f[1514];
    memset(f, k, sizeof f);
    memset(f, 0xFF, 6);
    memcpy(f + 6, "\2\0\0\0\0", 5);
    f[11] = (uint8_t)k;
    f[12] = TYPE >> 8, f[13] = TYPE & 0xFF;
    if (write(t, f, n) != (ssize_t)n)
        check("a frame into the TAP", 0);
}

static int ready(int s)
{
    struct pollfd p = { s, POLLIN, 0 };
    return poll(&p, 1, 0) == 1 && (p.revents & POLLIN);
}

static volatile struct tpacket2_hdr *slot(uint8_t *m, int k) { return (void *)(m + k * SLOT); }

int main(void)
{
    int index = 0, t = tap(&index), s = opened(SOCK_RAW, index), v;
    if (t < 0 || s < 0) {
        printf("packettest: no TAP or packet socket (errno %d)\n", errno);
        return 1;
    }
    socklen_t n = sizeof v;
    v = TPACKET_V2;
    check("the header's size", getsockopt(s, SOL_PACKET, PACKET_HDRLEN, &v, &n) == 0 && v == sizeof(struct tpacket2_hdr));
    v = 77;
    check("an unknown version", getsockopt(s, SOL_PACKET, PACKET_HDRLEN, &v, &n) < 0 && errno == EINVAL);
    check("an unknown option", setsockopt(s, SOL_PACKET, 99, &v, sizeof v) < 0 && errno == ENOPROTOOPT);
    check("no ring: no mmap", mmap(0, 4096, PROT_READ, MAP_SHARED, s, 0) == MAP_FAILED);
    check("bad sizes", ring(s, 1000, 4, SLOT, SLOTS) < 0 && errno == EINVAL && ring(s, 4096, 4, 40, 400) < 0 &&
                       ring(s, 4096, 4, SLOT, SLOTS + 1) < 0 && ring(s, 4096, 4, 8192, 2) < 0);
    check("the ring", ring(s, 4096, SLOTS / 2, SLOT, SLOTS) == 0);
    check("mapped: its size alone", mmap(0, 4096, PROT_READ, MAP_SHARED, s, 0) == MAP_FAILED && errno == EINVAL);
    uint8_t *m = mmap(0, SLOTS * SLOT, PROT_READ | PROT_WRITE, MAP_SHARED, s, 0);
    check("mapped", m != MAP_FAILED);
    if (m == MAP_FAILED)
        return 1;
    check("nothing yet", !ready(s) && slot(m, 0)->tp_status == TP_STATUS_KERNEL);

    time_t now = time(0);
    for (int k = 0; k < 3; k++)
        frame(t, k + 1, 100 + (size_t)k * 700);
    check("poll", ready(s));
    for (int k = 0; k < 3; k++) {
        volatile struct tpacket2_hdr *h = slot(m, k);
        uint8_t *f = (uint8_t *)h + h->tp_mac;
        struct sockaddr_ll *a = (void *)((uint8_t *)h + TPACKET_ALIGN(sizeof *h));
        check("the slot is ours", h->tp_status & TP_STATUS_USER);
        check("its lengths", h->tp_len == 100u + (unsigned)k * 700 && h->tp_snaplen == h->tp_len);
        check("its offsets", h->tp_net == h->tp_mac + 14 && h->tp_mac >= TPACKET2_HDRLEN);
        check("the frame", f[11] == k + 1 && f[12] == TYPE >> 8 && f[14] == k + 1 && f[h->tp_len - 1] == k + 1);
        check("from", a->sll_ifindex == index && a->sll_protocol == htons(TYPE) && a->sll_pkttype == PACKET_BROADCAST &&
                      a->sll_halen == 6 && a->sll_addr[5] == k + 1);
        check("the time", (time_t)h->tp_sec >= now && (time_t)h->tp_sec <= now + 5 && h->tp_nsec < 1000000000u);
    }
    check("not a fourth", slot(m, 3)->tp_status == TP_STATUS_KERNEL);
    for (int k = 0; k < 3; k++)
        slot(m, k)->tp_status = TP_STATUS_KERNEL;
    check("given back: poll quiet", !ready(s));

    /* round the ring's end, and past what it holds */
    struct tpacket_stats st;
    n = sizeof st;
    check("statistics", getsockopt(s, SOL_PACKET, PACKET_STATISTICS, &st, &n) == 0 && st.tp_packets == 3 && st.tp_drops == 0);
    for (int k = 0; k < SLOTS + 2; k++)
        frame(t, 10 + k, 60);
    int right = 1;
    for (int k = 0; k < SLOTS; k++) {
        volatile struct tpacket2_hdr *h = slot(m, (3 + k) % SLOTS);
        right &= (h->tp_status & TP_STATUS_USER) && ((uint8_t *)h)[h->tp_mac + 11] == 10 + k;
        h->tp_status = TP_STATUS_KERNEL;
    }
    check("eight, in order", right);
    n = sizeof st;
    check("two dropped", getsockopt(s, SOL_PACKET, PACKET_STATISTICS, &st, &n) == 0 && st.tp_packets == SLOTS + 2 &&
                         st.tp_drops == 2);
    n = sizeof st;
    check("read: from 0 again", getsockopt(s, SOL_PACKET, PACKET_STATISTICS, &st, &n) == 0 && !st.tp_packets && !st.tp_drops);

    /* a filter that keeps 40 bytes of frames whose byte 14 is 50, nothing else */
    struct sock_filter c[] = { BPF_STMT(BPF_LD | BPF_B | BPF_ABS, 14), BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 50, 0, 1),
                               BPF_STMT(BPF_RET | BPF_K, 40), BPF_STMT(BPF_RET | BPF_K, 0) };
    struct sock_fprog fp = { 4, c };
    check("a filter", setsockopt(s, SOL_SOCKET, SO_ATTACH_FILTER, &fp, sizeof fp) == 0);
    frame(t, 49, 200);
    frame(t, 50, 200);
    volatile struct tpacket2_hdr *h = slot(m, 3);
    check("cut to 40, the length told", (h->tp_status & TP_STATUS_USER) && h->tp_snaplen == 40 && h->tp_len == 200 &&
                                        ((uint8_t *)h)[h->tp_mac + 14] == 50);
    close(s);
    m[0] = 1;
    check("the mapping outlives the socket", m[0] == 1 && munmap(m, SLOTS * SLOT) == 0);

    /* without the Ethernet header, and with room before the frame */
    s = opened(SOCK_DGRAM, index);
    v = 64;
    check("PACKET_RESERVE", setsockopt(s, SOL_PACKET, PACKET_RESERVE, &v, sizeof v) == 0);
    check("a second ring", ring(s, 4096, SLOTS / 2, SLOT, SLOTS) == 0 && ring(s, 4096, 4, SLOT, SLOTS) < 0 && errno == EBUSY);
    m = mmap(0, SLOTS * SLOT, PROT_READ | PROT_WRITE, MAP_SHARED, s, 0);
    frame(t, 60, 300);
    if (m != MAP_FAILED) {
        h = slot(m, 0);
        check("from the network header on", (h->tp_status & TP_STATUS_USER) && h->tp_mac == h->tp_net && h->tp_len == 286 &&
                                            h->tp_mac >= TPACKET2_HDRLEN + 64 && ((uint8_t *)h)[h->tp_net] == 60);
        munmap(m, SLOTS * SLOT);
    } else {
        check("a second mapping", 0);
    }
    check("taken away", ring(s, 0, 0, 0, 0) == 0);
    frame(t, 61, 300);
    uint8_t b[2000];
    check("frames by read again", recv(s, b, sizeof b, 0) == 286 && b[0] == 61);
    close(s), close(t);

    /* lo: sent and received; the protocol as the filter's ancillary load has it (tcpdump -i any) */
    struct sock_filter ip[] = { BPF_STMT(BPF_LD | BPF_H | BPF_ABS, SKF_AD_OFF + SKF_AD_PROTOCOL),
                                BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0x0800, 0, 1),
                                BPF_STMT(BPF_RET | BPF_K, 65535), BPF_STMT(BPF_RET | BPF_K, 0) };
    fp.len = 4, fp.filter = ip;
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "lo");
    r.ifr_flags = IFF_UP;
    ioctl(u, SIOCSIFFLAGS, &r);
    s = socket(AF_PACKET, SOCK_DGRAM, 0);
    struct sockaddr_ll a = { .sll_family = AF_PACKET, .sll_protocol = htons(3 /* ETH_P_ALL */), .sll_ifindex = 1 }, from;
    check("a filter on the protocol", setsockopt(s, SOL_SOCKET, SO_ATTACH_FILTER, &fp, sizeof fp) == 0 &&
                                      bind(s, (void *)&a, sizeof a) == 0);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(9), .sin_addr = { htonl(INADDR_LOOPBACK) } };
    sendto(u, "lo!", 3, 0, (void *)&to, sizeof to);
    for (int k = 0; k < 2; k++) {
        socklen_t fl = sizeof from;
        ssize_t got = recvfrom(s, b, sizeof b, MSG_DONTWAIT, (void *)&from, &fl);
        check(k ? "received on lo" : "sent on lo", got == 31 && !memcmp(b + 28, "lo!", 3) && from.sll_ifindex == 1 &&
              from.sll_hatype == 772 && from.sll_pkttype == (k ? PACKET_HOST : PACKET_OUTGOING));
    }
    /* SO_LOCK_FILTER (dhcpcd's BPF sockets): set, told back; then the
       filter cannot be changed or taken off, nor the lock undone */
    v = 1;
    check("SO_LOCK_FILTER", setsockopt(s, SOL_SOCKET, SO_LOCK_FILTER, &v, sizeof v) == 0);
    v = 0, n = sizeof v;
    check("SO_LOCK_FILTER told", getsockopt(s, SOL_SOCKET, SO_LOCK_FILTER, &v, &n) == 0 && v == 1);
    check("a locked filter kept", setsockopt(s, SOL_SOCKET, SO_ATTACH_FILTER, &fp, sizeof fp) < 0 && errno == EPERM &&
                                  setsockopt(s, SOL_SOCKET, SO_DETACH_FILTER, &v, sizeof v) < 0 && errno == EPERM);
    v = 1;
    check("locked again", setsockopt(s, SOL_SOCKET, SO_LOCK_FILTER, &v, sizeof v) == 0);
    v = 0;
    check("the lock kept", setsockopt(s, SOL_SOCKET, SO_LOCK_FILTER, &v, sizeof v) < 0 && errno == EPERM);
    int s2 = socket(AF_PACKET, SOCK_DGRAM, 0);
    v = 1;
    check("locked without a filter: detach EPERM", setsockopt(s2, SOL_SOCKET, SO_LOCK_FILTER, &v, sizeof v) == 0 &&
          setsockopt(s2, SOL_SOCKET, SO_DETACH_FILTER, &v, sizeof v) < 0 && errno == EPERM);
    close(s2);
    close(s), close(u);
    if (!bad)
        printf("packettest: ok\n");
    return bad;
}

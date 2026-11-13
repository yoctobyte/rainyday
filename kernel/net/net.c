/* Gibux: Ethernet, ARP, IPv4 and ICMP echo. */
#include <stdint.h>
#include "net.h"
#include "socket.h"
#include "../proc.h"
#include "../kprintf.h"
#include "../lib/string.h"

struct netif netif;

static const uint8_t broadcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

/* ---- checksums ---- */

uint16_t inet_checksum(const void *data, size_t len, uint32_t sum)
{
    const uint8_t *p = data;
    while (len > 1) {
        sum += (uint32_t)(p[0] << 8 | p[1]);
        p += 2;
        len -= 2;
    }
    if (len)
        sum += (uint32_t)p[0] << 8;
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return htons((uint16_t)~sum);
}

uint32_t pseudo_sum(uint32_t src, uint32_t dst, uint8_t proto, uint16_t len)
{
    return (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + proto + len;
}

/* ---- Ethernet ---- */

/* every frame sent goes through here: ETH_P_ALL packet sockets see it */
int eth_output(const uint8_t *frame, size_t len)
{
    int r = netif.send ? netif.send(frame, len) : -1;
    if (r >= 0)
        packet_rx(frame, len, 1);
    return r;
}

static int eth_send(const uint8_t *dst_mac, uint16_t type, const void *payload, size_t len)
{
    uint8_t frame[ETH_HLEN + ETH_MTU];
    if (len > ETH_MTU)
        return -1;
    memcpy(frame, dst_mac, 6);
    memcpy(frame + 6, netif.mac, 6);
    frame[12] = (uint8_t)(type >> 8);
    frame[13] = (uint8_t)type;
    memcpy(frame + ETH_HLEN, payload, len);
    size_t total = ETH_HLEN + len;
    if (total < 60) {                   /* the minimum frame, padded */
        memset(frame + total, 0, 60 - total);
        total = 60;
    }
    return eth_output(frame, total);
}

/* ---- ARP ---- */

#define ARP_ENTRIES 16
#define ARP_PENDING 8

static struct {
    uint32_t ip;
    uint8_t mac[6];
    uint64_t when;
} arp_cache[ARP_ENTRIES];

/* IP packets waiting for an address */
static struct {
    uint32_t next_hop;
    uint64_t when;
    size_t len;
    uint8_t data[ETH_MTU];
} pending[ARP_PENDING];
static int pending_used[ARP_PENDING];

struct arp_pkt {
    uint16_t htype, ptype;
    uint8_t hlen, plen;
    uint16_t op;
    uint8_t sha[6];
    uint8_t spa[4];
    uint8_t tha[6];
    uint8_t tpa[4];
} __attribute__((packed));

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static const uint8_t *arp_lookup(uint32_t ip)
{
    for (int i = 0; i < ARP_ENTRIES; i++)
        if (arp_cache[i].ip == ip && arp_cache[i].when)
            return arp_cache[i].mac;
    return 0;
}

static void arp_learn(uint32_t ip, const uint8_t *mac)
{
    int slot = -1;
    uint64_t oldest = ~0UL;
    for (int i = 0; i < ARP_ENTRIES; i++) {
        if (arp_cache[i].ip == ip) {
            slot = i;
            break;
        }
        if (arp_cache[i].when < oldest) {
            oldest = arp_cache[i].when;
            slot = i;
        }
    }
    arp_cache[slot].ip = ip;
    memcpy(arp_cache[slot].mac, mac, 6);
    arp_cache[slot].when = ticks + 1;
    /* send what was waiting for this address */
    for (int i = 0; i < ARP_PENDING; i++)
        if (pending_used[i] && pending[i].next_hop == ip) {
            pending_used[i] = 0;
            eth_send(mac, ETH_P_IP, pending[i].data, pending[i].len);
        }
}

static void arp_send(uint16_t op, const uint8_t *tha, uint32_t tpa, const uint8_t *dst_mac)
{
    struct arp_pkt a;
    a.htype = htons(1);
    a.ptype = htons(ETH_P_IP);
    a.hlen = 6;
    a.plen = 4;
    a.op = htons(op);
    memcpy(a.sha, netif.mac, 6);
    put32(a.spa, netif.ip);
    memcpy(a.tha, tha, 6);
    put32(a.tpa, tpa);
    eth_send(dst_mac, ETH_P_ARP, &a, sizeof a);
}

static void arp_rx(const uint8_t *p, size_t len)
{
    if (len < sizeof(struct arp_pkt))
        return;
    const struct arp_pkt *a = (const struct arp_pkt *)p;
    if (ntohs(a->htype) != 1 || ntohs(a->ptype) != ETH_P_IP)
        return;
    uint32_t spa = get32(a->spa), tpa = get32(a->tpa);
    if (spa)
        arp_learn(spa, a->sha);
    if (ntohs(a->op) == 1 && tpa == netif.ip)       /* a request for us */
        arp_send(2, a->sha, spa, a->sha);
}

/* ---- IPv4 ---- */

struct ip_hdr {
    uint8_t vhl, tos;
    uint16_t len, id, frag;
    uint8_t ttl, proto;
    uint16_t sum;
    uint8_t src[4], dst[4];
} __attribute__((packed));

static uint16_t ip_id;

/* to ourselves: queued, and handled by the outermost sender (no recursion
   through the stack, which a reply to a reply would otherwise be) */
#define LOOP_SLOTS 32
static struct {
    size_t len;
    uint8_t data[ETH_MTU];
} loopq[LOOP_SLOTS];
static unsigned loop_head, loop_tail;
static int loop_busy;

static int loop_send(const uint8_t *pkt, size_t len)
{
    if (loop_tail - loop_head >= LOOP_SLOTS)
        return -1;
    unsigned slot = loop_tail++ % LOOP_SLOTS;
    memcpy(loopq[slot].data, pkt, len);
    loopq[slot].len = len;
    if (loop_busy)
        return 0;
    loop_busy = 1;
    while (loop_head != loop_tail) {
        static uint8_t copy[ETH_MTU];
        unsigned s = loop_head++ % LOOP_SLOTS;
        size_t n = loopq[s].len;
        memcpy(copy, loopq[s].data, n);
        net_rx_ip_local(copy, n);
    }
    loop_busy = 0;
    return 0;
}

static int ip_route(uint8_t *pkt, size_t total, uint32_t dst, int local);

int loopback_ok(void)
{
    return netif.lo_up && netif.lo_addr;
}

void lo_set_up(int up)
{
    netif.lo_up = up != 0;
    if (up && !netif.lo_addr)
        netif.lo_addr = 1;              /* Linux's inetdev gives lo 127.0.0.1/8 */
}

int ip_send(uint32_t src, uint32_t dst, uint8_t proto, const void *payload, size_t len)
{
    uint8_t pkt[ETH_MTU];
    int local = (dst >> 24) == 127 || (netif.up && dst == netif.ip);
    if ((!netif.up && !local) || len + sizeof(struct ip_hdr) > ETH_MTU)
        return -1;
    if ((dst >> 24) == 127 && !loopback_ok())
        return -1;
    if (!src)
        src = (dst >> 24) == 127 ? IP4(127, 0, 0, 1) : netif.ip;
    struct ip_hdr *h = (struct ip_hdr *)pkt;
    h->vhl = 0x45;
    h->tos = 0;
    h->len = htons((uint16_t)(sizeof *h + len));
    h->id = htons(ip_id++);
    h->frag = htons(0x4000);            /* don't fragment */
    h->ttl = 64;
    h->proto = proto;
    h->sum = 0;
    put32(h->src, src);
    put32(h->dst, dst);
    h->sum = inet_checksum(h, sizeof *h, 0);
    memcpy(pkt + sizeof *h, payload, len);
    return ip_route(pkt, sizeof *h + len, dst, local);
}

int ip_send_packet(uint8_t *pkt, size_t len, uint32_t dst)
{
    struct ip_hdr *h = (struct ip_hdr *)pkt;
    size_t hl = (size_t)(h->vhl & 15) * 4;
    if (len < sizeof *h || len > ETH_MTU || (h->vhl >> 4) != 4 || hl < 20 || hl > len)
        return -1;
    if (get32(h->dst))
        dst = get32(h->dst);
    else
        put32(h->dst, dst);
    int local = (dst >> 24) == 127 || (netif.up && dst == netif.ip);
    if ((!netif.up && !local) || ((dst >> 24) == 127 && !loopback_ok()))
        return -1;
    if (!get32(h->src))
        put32(h->src, (dst >> 24) == 127 ? IP4(127, 0, 0, 1) : netif.ip);
    if (!h->id)
        h->id = htons(ip_id++);
    h->len = htons((uint16_t)len);
    h->sum = 0;
    h->sum = inet_checksum(h, hl, 0);
    return ip_route(pkt, len, dst, local);
}

/* a whole packet out: broadcast, loopback, or to the next hop's address */
static int ip_route(uint8_t *pkt, size_t total, uint32_t dst, int local)
{
    if (dst == 0xFFFFFFFF || dst == (netif.ip | ~netif.mask))
        return eth_send(broadcast, ETH_P_IP, pkt, total);
    if (local)
        return loop_send(pkt, total);
    uint32_t hop = (dst & netif.mask) == (netif.ip & netif.mask) ? dst : netif.gw;
    const uint8_t *mac = arp_lookup(hop);
    if (mac)
        return eth_send(mac, ETH_P_IP, pkt, total);
    /* park it and ask */
    int slot = -1;
    for (int i = 0; i < ARP_PENDING; i++)
        if (!pending_used[i]) {
            slot = i;
            break;
        }
    if (slot < 0) {
        slot = 0;                       /* drop the oldest-ish */
        for (int i = 1; i < ARP_PENDING; i++)
            if (pending[i].when < pending[slot].when)
                slot = i;
    }
    pending_used[slot] = 1;
    pending[slot].next_hop = hop;
    pending[slot].when = ticks;
    pending[slot].len = total;
    memcpy(pending[slot].data, pkt, total);
    static const uint8_t zero[6];
    arp_send(1, zero, hop, broadcast);
    return 0;
}

/* ---- ICMP ---- */

static void icmp_rx(uint32_t src, const uint8_t *msg, size_t len)
{
    if (len < 8 || inet_checksum(msg, len, 0) != 0)
        return;
    if (msg[0] == 8) {                  /* echo request: answer it */
        uint8_t reply[ETH_MTU];
        if (len > sizeof reply)
            return;
        memcpy(reply, msg, len);
        reply[0] = 0;
        reply[2] = reply[3] = 0;
        uint16_t sum = inet_checksum(reply, len, 0);
        memcpy(reply + 2, &sum, 2);
        ip_send(0, src, IPPROTO_ICMP, reply, len);
    } else if (msg[0] == 0) {
        icmp_rx_reply(src, msg, len);
    }
}

void net_rx_ip_local(const uint8_t *p, size_t len)
{
    if (len < sizeof(struct ip_hdr))
        return;
    const struct ip_hdr *h = (const struct ip_hdr *)p;
    size_t hl = (size_t)(h->vhl & 15) * 4;
    size_t total = ntohs(h->len);
    if ((h->vhl >> 4) != 4 || hl < 20 || total > len || total < hl)
        return;
    if (inet_checksum(h, hl, 0) != 0)
        return;
    if (ntohs(h->frag) & 0x3FFF)
        return;                         /* fragments: not reassembled */
    uint32_t src = get32(h->src), dst = get32(h->dst);
    if ((!netif.up || (dst != netif.ip && dst != 0xFFFFFFFF && dst != (netif.ip | ~netif.mask))) &&
        (dst >> 24) != 127)
        return;
    raw_ip_rx(p, total, h->proto, src, dst);
    const uint8_t *payload = p + hl;
    size_t plen = total - hl;
    switch (h->proto) {
    case IPPROTO_ICMP: icmp_rx(src, payload, plen); break;
    case IPPROTO_UDP:  udp_rx(src, dst, payload, plen); break;
    case IPPROTO_TCP:  tcp_rx(src, dst, payload, plen); break;
    }
}

void net_rx(const uint8_t *frame, size_t len)
{
    if (len < ETH_HLEN)
        return;
    packet_rx(frame, len, 0);
    uint16_t type = (uint16_t)(frame[12] << 8 | frame[13]);
    if (type == ETH_P_ARP)
        arp_rx(frame + ETH_HLEN, len - ETH_HLEN);
    else if (type == ETH_P_IP)
        net_rx_ip_local(frame + ETH_HLEN, len - ETH_HLEN);
}

void net_timer(void)
{
    if (!netif.up)
        return;
    /* parked packets older than three seconds: give up */
    for (int i = 0; i < ARP_PENDING; i++)
        if (pending_used[i] && ticks - pending[i].when > 3 * HZ)
            pending_used[i] = 0;
    tcp_timer();
}

void net_init(void)
{
    if (virtio_net_init() < 0 && e1000_init() < 0)
        return;
    /* QEMU's user-mode network: we are 10.0.2.15, the host is 10.0.2.2 */
    netif.ip = IP4(10, 0, 2, 15);
    netif.mask = IP4(255, 255, 255, 0);
    netif.gw = IP4(10, 0, 2, 2);
    netif.dns = IP4(10, 0, 2, 3);
    netif.present = 1;
    netif.up = 1;
    kprintf("gibux: net 10.0.2.15/24 via 10.0.2.2\n");
}

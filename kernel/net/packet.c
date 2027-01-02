/* Rainyday: packet sockets (AF_PACKET) and raw IP sockets (AF_INET, SOCK_RAW),
   with classic BPF socket filters.

   A packet socket sees the Ethernet frames of the interface it is bound to
   (or of all of them) whose type it asked for (or all, ETH_P_ALL, which
   also sees what is sent): whole
   (SOCK_RAW) or from the network header on (SOCK_DGRAM), with where each
   came from as a struct sockaddr_ll. It sends frames as given (SOCK_RAW) or
   behind a header the kernel makes for the address it is sent to
   (SOCK_DGRAM). DHCP clients use one before the interface has an address.

   A raw IP socket gets a copy of each IPv4 packet for this host with its
   protocol, header and all, as on Linux; it sends a payload behind a header
   the kernel makes, or, with IP_HDRINCL (always so for IPPROTO_RAW), the
   whole packet, the kernel filling in the length, checksum and, when 0,
   the identification and source.

   PACKET_RX_RING (ticket 0205; libpcap, so tcpdump, takes nothing else):
   frames go into a ring of slots the program maps, each with a header
   (TPACKET_V2's; libpcap tries V3 first and takes V2 when that is
   refused) whose status word says whose the slot is. A frame that finds
   no free slot is dropped and counted (PACKET_STATISTICS).

   Both need root (CAP_NET_RAW). */
#include <stdint.h>
#include "../uabi.h"
#include "net.h"
#include "socket.h"
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../bpf.h"
#include "../errno.h"
#include "../uaccess.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#include "../ns.h"
#include "../mm.h"
#include "asm/barrier.h"

#define ETH_P_ALL 0x0003

#define PACKET_HOST      0
#define PACKET_BROADCAST 1
#define PACKET_MULTICAST 2
#define PACKET_OTHERHOST 3
#define PACKET_OUTGOING  4

#define ARPHRD_ETHER 1
#define IFINDEX_LO   1

#define IPPROTO_RAW 255

struct sockaddr_ll_k {
    uint16_t family;
    uint16_t protocol;          /* network order */
    int32_t ifindex;
    uint16_t hatype;
    uint8_t pkttype, halen;
    uint8_t addr[8];
};

/* ---- classic BPF ---- */

struct bpf_ctx {                /* what the ancillary loads read */
    uint16_t proto;
    uint8_t pkttype;
    int ifindex;
};

#define SKF_AD_OFF      (-0x1000)
#define SKF_AD_PROTOCOL 0
#define SKF_AD_PKTTYPE  4
#define SKF_AD_IFINDEX  8
#define SKF_AD_MAX      64

/* a load at offset k of size bytes: 0 when it is past the end */
struct pkt_ref { const uint8_t *p; uint32_t len; const struct bpf_ctx *c; };

static int pkt_load(const void *ctx, uint32_t k, int size, uint32_t *out)
{
    const struct pkt_ref *r = ctx;
    const uint8_t *p = r->p;
    uint32_t len = r->len;
    const struct bpf_ctx *c = r->c;
    if ((int32_t)k < 0 && (int32_t)k >= SKF_AD_OFF) {
        int32_t ad = (int32_t)k - SKF_AD_OFF;
        if (ad == SKF_AD_PROTOCOL)
            *out = c->proto;            /* (host order, as Linux: compared with 0x800 for IPv4) */
        else if (ad == SKF_AD_PKTTYPE)
            *out = c->pkttype;
        else if (ad == SKF_AD_IFINDEX)
            *out = (uint32_t)c->ifindex;
        else
            return 0;
        return 1;
    }
    if (k > len || (uint32_t)size > len - k)
        return 0;
    if (size == 4)
        *out = (uint32_t)p[k] << 24 | (uint32_t)p[k + 1] << 16 | (uint32_t)p[k + 2] << 8 | p[k + 3];
    else if (size == 2)
        *out = (uint32_t)p[k] << 8 | p[k + 1];
    else
        *out = p[k];
    return 1;
}

/* SO_ATTACH_FILTER: struct sock_fprog { unsigned short len; struct sock_filter *filter; } */
long sock_attach_filter(struct socket *s, unsigned long val, uint64_t len)
{
    uint8_t fprog[2 * UWORD];
    if (len < 2 * UWORD || copy_from_user(fprog, val, sizeof fprog))
        return -EFAULT;
    uint16_t n;
    memcpy(&n, fprog, 2);
    uint64_t prog = get_word(fprog + UWORD);    /* (word-aligned after the short) */
    if (n < 1 || n > BPF_MAXINSNS)
        return -EINVAL;
    struct sock_filter_k *f = kmalloc((size_t)n * sizeof *f);
    if (!f)
        return -ENOMEM;
    if (copy_from_user(f, prog, (uint64_t)n * sizeof *f)) {
        kfree(f);
        return -EFAULT;
    }
    int r = bpf_check(f, n);
    if (r >= 0 && s->filter_locked)
        r = -EPERM;                     /* locked by another thread while the copy slept */
    if (r < 0) {
        kfree(f);
        return r;
    }
    kfree(s->filter);
    s->filter = f;
    s->filter_len = n;
    return 0;
}

static uint32_t filter_keep(struct socket *s, const uint8_t *p, size_t len, const struct bpf_ctx *c)
{
    if (!s->filter)
        return (uint32_t)len;
    struct pkt_ref r = { p, (uint32_t)len, c };
    uint32_t keep = bpf_run(s->filter, s->filter_len, pkt_load, &r, (uint32_t)len);
    return keep < len ? keep : (uint32_t)len;
}

static void put_ll(struct sockaddr_ll_k *sa, uint16_t proto, int ifindex, int pkttype,
                   const uint8_t *mac)
{
    memset(sa, 0, sizeof *sa);
    sa->family = AF_PACKET;
    sa->protocol = htons(proto);
    sa->ifindex = ifindex;
    sa->hatype = ifindex == IFINDEX_LO ? 772 /* ARPHRD_LOOPBACK */ : ARPHRD_ETHER;
    sa->pkttype = (uint8_t)pkttype;
    sa->halen = 6;
    memcpy(sa->addr, mac, 6);
}

/* ---- the receive ring ---- */

#define TP2_HDR   32                    /* struct tpacket2_hdr */
#define TP_ALIGN(n) (((n) + 15) & ~15u)
#define TP2_LL    (TP_ALIGN(TP2_HDR) + 20)      /* TPACKET2_HDRLEN: with the sockaddr_ll behind it */
#define TP_USER   1u                    /* tp_status: the program's; */
#define TP_LOSING 4u                    /* and frames were dropped before it */
#define RING_MOST (256ull << 20)

struct pring {
    struct inode *ip;                   /* its memory: the mappings hold it too */
    uint32_t frame, frames, block, per_block;   /* bytes a slot, slots, bytes a block, slots a block */
    uint32_t head;                      /* the next slot to fill */
    uint32_t last;                      /* the one filled last */
};

void packet_ring_free(struct socket *s)
{
    if (s->pring) {
        inode_drop(s->pring->ip);
        kfree(s->pring);
        s->pring = 0;
    }
}

/* struct tpacket_req: block size, blocks, frame size, frames; all 0: the ring gone */
static long ring_make(struct socket *s, unsigned long val, uint64_t len)
{
    uint32_t q[4];
    if (len < sizeof q)
        return -EINVAL;
    if (copy_from_user(q, val, sizeof q))
        return -EFAULT;
    if (!q[1]) {
        if (q[3])
            return -EINVAL;
        packet_ring_free(s);
        return 0;
    }
    if (s->pring)
        return -EBUSY;
    if (!q[0] || (q[0] & (PAGE_SIZE - 1)) || (q[2] & 15) || q[2] < TP2_LL + (uint32_t)s->tp_reserve || q[2] > q[0] ||
        (uint64_t)(q[0] / q[2]) * q[1] != q[3])
        return -EINVAL;
    uint64_t size = (uint64_t)q[0] * q[1];
    if (size > RING_MOST)
        return -ENOMEM;
    struct pring *r = kzalloc(sizeof *r);
    if (!r || !(r->ip = fs_anon_file(0600, "packet-ring"))) {
        kfree(r);
        return -ENOMEM;
    }
    inode_hold(r->ip);
    r->ip->size = size;
    for (uint64_t i = 0; i < size / PAGE_SIZE; i++) {
        uint64_t pa = 0;
        if (fs_page(r->ip, i, &pa, 1) < 0 || !pa) {
            inode_drop(r->ip);
            kfree(r);
            return -ENOMEM;
        }
    }
    r->ip->seals = F_SEAL_SEAL | F_SEAL_GROW | F_SEAL_SHRINK;
    r->frame = q[2], r->frames = q[3], r->block = q[0], r->per_block = q[0] / q[2];
    s->pring = r;
    return 0;
}

struct inode *packet_ring_pages(struct socket *s, uint64_t off, uint64_t len)
{
    return s->domain == AF_PACKET && s->pring && !off && PAGE_ROUND_UP(len) == s->pring->ip->size ? s->pring->ip : 0;
}

/* slot k's byte at in the ring's memory; 0: its page gone (a hole punched in it) */
static uint8_t *slot_at(const struct pring *r, uint32_t k, uint32_t at)
{
    uint64_t o = (uint64_t)(k / r->per_block) * r->block + (uint64_t)(k % r->per_block) * r->frame + at;
    uint64_t pa = o / PAGE_SIZE < r->ip->npages ? r->ip->pages[o / PAGE_SIZE] : 0;
    return pa ? (uint8_t *)P2V(pa) + o % PAGE_SIZE : 0;
}

static void slot_put(const struct pring *r, uint32_t k, uint32_t at, const void *data, uint32_t n)
{
    const uint8_t *src = data;
    while (n) {
        uint8_t *p = slot_at(r, k, at);
        uint32_t c = PAGE_SIZE - (uint32_t)((unsigned long)p & (PAGE_SIZE - 1));
        if (!p)
            return;
        if (c > n)
            c = n;
        memcpy(p, src, c);
        src += c, at += c, n -= c;
    }
}

static uint32_t slot_status(const struct pring *r, uint32_t k)
{
    const uint8_t *p = slot_at(r, k, 0);        /* (16-aligned: a word never crosses a page) */
    return p ? *(const volatile uint32_t *)(const void *)p : TP_USER;
}

int packet_ring_poll(struct socket *s)
{
    return s->pring && slot_status(s->pring, s->pring->last) != 0;
}

/* a frame (n bytes, full before the filter cut it) into the next slot */
static void ring_rx(struct socket *s, const struct sockaddr_ll_k *from, const uint8_t *p, uint32_t n, uint32_t full)
{
    struct pring *r = s->pring;
    if (slot_status(r, r->head)) {
        s->tp_drops++;
        return;
    }
    dma_rmb();                          /* (the program is done with the slot) */
    uint32_t mac, net;
    if (s->type == SOCK_DGRAM) {
        mac = net = TP_ALIGN(TP2_LL) + 16 + (uint32_t)s->tp_reserve;
    } else {
        net = TP_ALIGN(TP2_LL + 16) + (uint32_t)s->tp_reserve;
        mac = net - ETH_HLEN;
    }
    uint32_t room = mac < r->frame ? r->frame - mac : 0;
    if (n > room)
        n = room;
    int64_t sec, ns;
    realtime_now(&sec, &ns);
    struct {
        uint32_t status, len, snaplen;
        uint16_t mac, net;
        uint32_t sec, nsec;
        uint16_t vlan_tci, vlan_tpid;
        uint8_t pad[4];
    } h = { 0, full, n, (uint16_t)mac, (uint16_t)net, (uint32_t)sec, (uint32_t)ns, 0, 0, { 0 } };
    slot_put(r, r->head, mac, p, n);
    slot_put(r, r->head, TP_ALIGN(TP2_HDR), from, sizeof *from);
    slot_put(r, r->head, 4, &h.len, sizeof h - 4);
    dma_wmb();                          /* all of it before the word that gives it away */
    uint8_t *st = slot_at(r, r->head, 0);
    if (st)
        *(volatile uint32_t *)(void *)st = TP_USER | (s->tp_drops ? TP_LOSING : 0);
    r->last = r->head;
    r->head = r->head + 1 == r->frames ? 0 : r->head + 1;
    wakeup(s);
    sock_poll_wake(s);
}

/* ---- options (SOL_PACKET) ---- */

enum { P_ADD_MEMBERSHIP = 1, P_DROP_MEMBERSHIP, P_RX_RING = 5, P_STATISTICS, P_AUXDATA = 8, P_VERSION = 10, P_HDRLEN,
       P_RESERVE, P_QDISC_BYPASS = 20, P_IGNORE_OUTGOING = 23 };

long packet_setsockopt(struct socket *s, int opt, unsigned long val, uint64_t len)
{
    if (opt == P_RX_RING)
        return ring_make(s, val, len);
    if (opt == P_ADD_MEMBERSHIP || opt == P_DROP_MEMBERSHIP)
        return len < 16 ? -EINVAL : 0;  /* (the drivers let everything through that the card does) */
    int32_t v;
    if (len < 4)
        return -EINVAL;
    if (copy_from_user(&v, val, 4))
        return -EFAULT;
    switch (opt) {
    case P_AUXDATA:
        s->auxdata = v != 0;
        return 0;
    case P_VERSION:                     /* TPACKET_V2 alone (1; V1 is 0, V3 2) */
        return s->pring ? -EBUSY : v == 1 ? 0 : -EINVAL;
    case P_RESERVE:
        if (s->pring)
            return -EBUSY;
        if (v < 0 || v > 4096)
            return -EINVAL;
        s->tp_reserve = v;
        return 0;
    case P_QDISC_BYPASS:                /* (no queueing here to go round) */
        return 0;
    case P_IGNORE_OUTGOING:
        if (v < 0 || v > 1)
            return -EINVAL;
        s->tp_ignore_out = v;
        return 0;
    }
    return -ENOPROTOOPT;
}

long packet_getsockopt(struct socket *s, int opt, unsigned long val, unsigned long lenp)
{
    uint32_t len, v[2] = { 0, 0 }, n = 4;
    if (get_user(len, lenp))
        return -EFAULT;
    switch (opt) {
    case P_STATISTICS:                  /* struct tpacket_stats: packets (the dropped with them), drops; from 0 again */
        v[0] = s->tp_packets, v[1] = s->tp_drops;
        s->tp_packets = s->tp_drops = 0;
        n = 8;
        break;
    case P_AUXDATA:         v[0] = (uint32_t)s->auxdata; break;
    case P_VERSION:         v[0] = 1; break;
    case P_RESERVE:         v[0] = (uint32_t)s->tp_reserve; break;
    case P_IGNORE_OUTGOING: v[0] = (uint32_t)s->tp_ignore_out; break;
    case P_HDRLEN:                      /* in: a version; out: its header's size */
        if (len < 4)
            return -EINVAL;
        if (copy_from_user(v, val, 4))
            return -EFAULT;
        if (v[0] != 1)
            return -EINVAL;
        v[0] = TP2_HDR;
        break;
    default:
        return -ENOPROTOOPT;
    }
    if (len > n)
        len = n;
    if (copy_to_user(val, v, len))
        return -EFAULT;
    return put_user(len, lenp);
}

/* ---- packet sockets ---- */

static int packet_socks;                /* how many there are: none, nothing to copy for them */

struct socket *packet_socket(int type, int proto, int *err)
{
    *err = 0;
    if (type != SOCK_RAW && type != SOCK_DGRAM) {
        *err = -ESOCKTNOSUPPORT;
        return 0;
    }
    if (!capable(CAP_NET_RAW)) {
        *err = -EPERM;
        return 0;
    }
    struct socket *s = sock_new(type, ntohs((uint16_t)proto));
    if (!s) {
        *err = -ENOMEM;
        return 0;
    }
    s->domain = AF_PACKET;
    s->ifindex = 0;
    packet_socks++;
    return s;
}

long packet_bind(struct socket *s, unsigned long addr, uint64_t len)
{
    struct sockaddr_ll_k sa;
    if (len < 12)
        return -EINVAL;
    memset(&sa, 0, sizeof sa);
    if (copy_from_user(&sa, addr, len < sizeof sa ? len : sizeof sa))
        return -EFAULT;
    if (sa.family != AF_PACKET)
        return -EINVAL;
    if (sa.ifindex && sa.ifindex != IFINDEX_LO && !netdev_by_index(sa.ifindex))
        return -ENODEV;
    s->ifindex = sa.ifindex;
    if (sa.protocol)
        s->proto = ntohs(sa.protocol);
    return 0;
}

/* the sender's sockaddr_ll, for recvfrom and recvmsg; its length is 18 */
uint32_t packet_name(const struct dgram *d, void *out, uint32_t room)
{
    struct sockaddr_ll_k sa;
    put_ll(&sa, d->eproto, d->ifindex, d->pkttype, d->mac);
    memcpy(out, &sa, room < sizeof sa ? room : sizeof sa);
    return 18;
}

long packet_getname(struct socket *s, unsigned long addr, unsigned long lenp)
{
    uint32_t len;
    if (get_user(len, lenp))
        return -EFAULT;
    struct sockaddr_ll_k sa;
    static const uint8_t none[6];
    struct netdev *d = netdev_by_index(s->ifindex);
    put_ll(&sa, (uint16_t)s->proto, s->ifindex, 0, d ? d->mac : none);
    uint32_t k = len < sizeof sa ? len : (uint32_t)sizeof sa;
    if (copy_to_user(addr, &sa, k))
        return -EFAULT;
    len = 18;
    return put_user(len, lenp);
}

/* a frame on the interface of this number, address and namespace, received or (outgoing) sent */
static void tap(int index, const uint8_t *own, struct ns *net, const uint8_t *frame, size_t len, int outgoing)
{
    if (len < ETH_HLEN)
        return;
    uint16_t type = (uint16_t)(frame[12] << 8 | frame[13]);
    static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    int pkttype = outgoing ? PACKET_OUTGOING :
                  memcmp(frame, bcast, 6) == 0 ? PACKET_BROADCAST :
                  (frame[0] & 1) ? PACKET_MULTICAST :
                  memcmp(frame, own, 6) == 0 ? PACKET_HOST : PACKET_OTHERHOST;
    struct bpf_ctx c = { type, (uint8_t)pkttype, index };
    for (struct socket *s = sock_first(); s; s = s->next) {
        if (s->domain != AF_PACKET || !s->proto || s->net != net)
            continue;
        if (s->proto != ETH_P_ALL && (s->proto != type || outgoing))
            continue;
        if ((s->ifindex && s->ifindex != index) || (outgoing && s->tp_ignore_out))
            continue;
        const uint8_t *p = frame;
        size_t n = len;
        if (s->type == SOCK_DGRAM) {
            p += ETH_HLEN;
            n -= ETH_HLEN;
        }
        uint32_t keep = filter_keep(s, p, n, &c);
        if (!keep)
            continue;
        s->tp_packets++;
        if (s->pring) {
            struct sockaddr_ll_k from;
            put_ll(&from, type, index, pkttype, frame + 6);
            ring_rx(s, &from, p, keep, (uint32_t)n);
            continue;
        }
        if (rq_full(s, keep < 65535 ? keep : 65535))
            s->tp_drops++;
        struct dgram meta;
        memset(&meta, 0, sizeof meta);
        memcpy(meta.mac, frame + 6, 6);
        meta.pkttype = (uint8_t)pkttype;
        meta.ifindex = (uint8_t)index;
        meta.eproto = type;
        dgram_deliver(s, &meta, p, keep < 65535 ? keep : 65535);
    }
}

void packet_rx(struct netdev *d, const uint8_t *frame, size_t len, int outgoing)
{
    if (packet_socks)
        tap(d->index, d->mac, d->net, frame, len, outgoing);
}

/* a packet through lo: sent and received there, behind an Ethernet header of zeros, as Linux's */
void packet_lo(const uint8_t *pkt, size_t len, uint16_t type)
{
    if (!packet_socks)
        return;
    uint8_t *f = kmalloc(ETH_HLEN + len);
    if (!f)
        return;
    memset(f, 0, ETH_HLEN);
    f[12] = (uint8_t)(type >> 8), f[13] = (uint8_t)type;
    memcpy(f + ETH_HLEN, pkt, len);
    static const uint8_t none[6];
    tap(IFINDEX_LO, none, net_now(), f, ETH_HLEN + len, 1);
    tap(IFINDEX_LO, none, net_now(), f, ETH_HLEN + len, 0);
    kfree(f);
}

void packet_gone(void) { packet_socks--; }

/* addr: a user struct sockaddr_ll, or 0 */
long packet_send(struct socket *s, const char *buf, uint64_t n, unsigned long addr, uint64_t alen)
{
    int ifindex = s->ifindex;
    uint16_t proto = (uint16_t)s->proto;
    const uint8_t *dst = 0;
    struct sockaddr_ll_k sa;
    if (addr) {
        if (alen < 12)
            return -EINVAL;
        memset(&sa, 0, sizeof sa);
        if (copy_from_user(&sa, addr, alen < sizeof sa ? alen : sizeof sa))
            return -EFAULT;
        if (sa.family != AF_PACKET)
            return -EINVAL;
        if (sa.ifindex)
            ifindex = sa.ifindex;
        if (sa.protocol)
            proto = ntohs(sa.protocol);
        if (alen >= 12 + 6u)
            dst = sa.addr;
    }
    struct netdev *d = netdev_by_index(ifindex);        /* (its own namespace's: the second audit's network H2) */
    if (!d)
        return ifindex ? -ENXIO : -EDESTADDRREQ;
    uint8_t frame[ETH_HLEN + ETH_MTU];
    size_t len;
    if (s->type == SOCK_RAW) {
        if (n < ETH_HLEN || n > sizeof frame)
            return n < ETH_HLEN ? -EINVAL : -EMSGSIZE;
        memcpy(frame, buf, n);
        len = n;
    } else {
        if (!dst)
            return -EDESTADDRREQ;
        if (n > ETH_MTU)
            return -EMSGSIZE;
        memcpy(frame, dst, 6);
        memcpy(frame + 6, d->mac, 6);
        frame[12] = (uint8_t)(proto >> 8);
        frame[13] = (uint8_t)proto;
        memcpy(frame + ETH_HLEN, buf, n);
        len = ETH_HLEN + n;
    }
    if (len < 60) {                     /* the minimum frame, padded */
        memset(frame + len, 0, 60 - len);
        len = 60;
    }
    if (eth_output(d, frame, len) < 0)
        return -ENOBUFS;
    return (long)n;
}

/* ---- raw IP sockets ---- */

/* an IPv4 packet for this host: a copy to each raw socket of its protocol */
int raw_ip_rx(const uint8_t *pkt, size_t len, uint8_t proto, uint32_t src, uint32_t dst)
{
    int took = 0;
    struct netdev *d = net_addr_dev(dst);
    struct bpf_ctx c = { ETH_P_IP, PACKET_HOST, d ? d->index : IFINDEX_LO };
    for (struct socket *s = sock_first(); s; s = s->next) {
        if (s->domain != AF_INET || s->v6 || s->type != SOCK_RAW || s->proto != proto || s->net != net_now())
            continue;
        if ((s->lip && s->lip != dst) || (s->o.bindif && s->o.bindif != net_rx_pkt.iif))
            continue;
        if (s->connected && s->rip != src)
            continue;
        size_t ihl = (size_t)(pkt[0] & 15) * 4;
        if (s->icmp_filter && proto == IPPROTO_ICMP && len > ihl && pkt[ihl] < 32 && (s->icmp_filter >> pkt[ihl] & 1))
            continue;                   /* (ICMP_FILTER) */
        uint32_t keep = filter_keep(s, pkt, len, &c);
        if (!keep || !cg_in(s->cg))
            continue;
        struct dgram meta;
        memset(&meta, 0, sizeof meta);
        meta.src = src;
        dgram_deliver(s, &meta, pkt, keep);
        took = 1;
    }
    return took;
}

long raw_send(struct socket *s, uint32_t dst, const char *buf, uint64_t n)
{
    if (s->hdrincl || s->proto == IPPROTO_RAW) {
        if (n < 20 || n > ETH_MTU)
            return n < 20 ? -EINVAL : -EMSGSIZE;
        uint8_t pkt[ETH_MTU];
        memcpy(pkt, buf, n);
        sock_tx_begin(s, dst);
        int r = ip_send_packet(pkt, n, dst);
        sock_tx_end();
        if (r < 0)
            return r == IP_FILTERED ? -EPERM : -ENETUNREACH;
        return (long)n;
    }
    if (n > ETH_MTU - 20)
        return -EMSGSIZE;
    uint32_t src = sock_tx_begin(s, dst);
    int r = ip_send(src, dst, (uint8_t)s->proto, buf, n);
    sock_tx_end();
    if (r < 0)
        return r == IP_FILTERED ? -EPERM : -ENETUNREACH;
    return (long)n;
}

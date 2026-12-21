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
            *out = htons(c->proto);     /* as Linux: in network order */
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

/* ---- packet sockets ---- */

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
    if (sa.ifindex && sa.ifindex != IFINDEX_LO && (!net_in_first() || !netdev_by_index(sa.ifindex)))
        return -ENODEV;                 /* (the devices are the first namespace's: not seen from another) */
    s->ifindex = sa.ifindex;
    if (sa.protocol)
        s->proto = ntohs(sa.protocol);
    return 0;
}

static void put_ll(struct sockaddr_ll_k *sa, uint16_t proto, int ifindex, int pkttype,
                   const uint8_t *mac)
{
    memset(sa, 0, sizeof *sa);
    sa->family = AF_PACKET;
    sa->protocol = htons(proto);
    sa->ifindex = ifindex;
    sa->hatype = ARPHRD_ETHER;
    sa->pkttype = (uint8_t)pkttype;
    sa->halen = 6;
    memcpy(sa->addr, mac, 6);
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

/* a frame on interface d, received or (outgoing) sent */
void packet_rx(struct netdev *d, const uint8_t *frame, size_t len, int outgoing)
{
    if (len < ETH_HLEN)
        return;
    uint16_t type = (uint16_t)(frame[12] << 8 | frame[13]);
    static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    int pkttype = outgoing ? PACKET_OUTGOING :
                  memcmp(frame, bcast, 6) == 0 ? PACKET_BROADCAST :
                  (frame[0] & 1) ? PACKET_MULTICAST :
                  memcmp(frame, d->mac, 6) == 0 ? PACKET_HOST : PACKET_OTHERHOST;
    struct bpf_ctx c = { type, (uint8_t)pkttype, d->index };
    for (struct socket *s = sock_first(); s; s = s->next) {
        if (s->domain != AF_PACKET || !s->proto || s->net != net_first())
            continue;                   /* (the devices are the first namespace's) */
        if (s->proto != ETH_P_ALL && (s->proto != type || outgoing))
            continue;
        if (s->ifindex && s->ifindex != d->index)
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
        struct dgram meta;
        memset(&meta, 0, sizeof meta);
        memcpy(meta.mac, frame + 6, 6);
        meta.pkttype = (uint8_t)pkttype;
        meta.ifindex = d->index;
        meta.eproto = type;
        dgram_deliver(s, &meta, p, keep);
    }
}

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
    struct netdev *d = net_in_first() ? netdev_by_index(ifindex) : 0;   /* (another namespace has none:
                                                                       the second audit's network H2) */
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
        if (s->lip && s->lip != dst)
            continue;
        if (s->connected && s->rip != src)
            continue;
        uint32_t keep = filter_keep(s, pkt, len, &c);
        if (!keep)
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
        if (ip_send_packet(pkt, n, dst) < 0)
            return -ENETUNREACH;
        return (long)n;
    }
    if (n > ETH_MTU - 20)
        return -EMSGSIZE;
    if (ip_send(s->lip, dst, (uint8_t)s->proto, buf, n) < 0)
        return -ENETUNREACH;
    return (long)n;
}

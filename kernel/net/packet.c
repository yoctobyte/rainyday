/* Gibux: packet sockets (AF_PACKET) and raw IP sockets (AF_INET, SOCK_RAW),
   with classic BPF socket filters.

   A packet socket sees the Ethernet frames of eth0 (ifindex 2) whose type
   it asked for (or all, ETH_P_ALL, which also sees what is sent): whole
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
#include "net.h"
#include "socket.h"
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"

#define ETH_P_ALL 0x0003

#define PACKET_HOST      0
#define PACKET_BROADCAST 1
#define PACKET_MULTICAST 2
#define PACKET_OTHERHOST 3
#define PACKET_OUTGOING  4

#define ARPHRD_ETHER 1
#define IFINDEX_ETH  2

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

struct sock_filter_k {
    uint16_t code;
    uint8_t jt, jf;
    uint32_t k;
};

struct bpf_ctx {                /* what the ancillary loads read */
    uint16_t proto;
    uint8_t pkttype;
    int ifindex;
};

#define BPF_CLASS(c) ((c) & 0x07)
#define BPF_LD   0x00
#define BPF_LDX  0x01
#define BPF_ST   0x02
#define BPF_STX  0x03
#define BPF_ALU  0x04
#define BPF_JMP  0x05
#define BPF_RET  0x06
#define BPF_MISC 0x07
#define BPF_SIZE(c) ((c) & 0x18)
#define BPF_W 0x00
#define BPF_H 0x08
#define BPF_B 0x10
#define BPF_MODE(c) ((c) & 0xE0)
#define BPF_IMM 0x00
#define BPF_ABS 0x20
#define BPF_IND 0x40
#define BPF_MEM 0x60
#define BPF_LEN 0x80
#define BPF_MSH 0xA0
#define BPF_OP(c) ((c) & 0xF0)
#define BPF_SRC(c) ((c) & 0x08)
#define BPF_X 0x08
#define BPF_RVAL(c) ((c) & 0x18)
#define BPF_A 0x10
#define BPF_MEMWORDS 16
#define BPF_MAXINSNS 4096

#define SKF_AD_OFF      (-0x1000)
#define SKF_AD_PROTOCOL 0
#define SKF_AD_PKTTYPE  4
#define SKF_AD_IFINDEX  8
#define SKF_AD_MAX      64

/* a load at offset k of size bytes: 0 when it is past the end */
static int bpf_load(const uint8_t *p, uint32_t len, const struct bpf_ctx *c, uint32_t k,
                    int size, uint32_t *out)
{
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

/* how many bytes of the packet to keep: 0 drops it */
static uint32_t bpf_run(const struct sock_filter_k *f, int n, const uint8_t *p, uint32_t len,
                        const struct bpf_ctx *c)
{
    uint32_t A = 0, X = 0, M[BPF_MEMWORDS];
    memset(M, 0, sizeof M);
    for (int pc = 0; pc < n; pc++) {
        const struct sock_filter_k *i = &f[pc];
        uint16_t code = i->code;
        uint32_t k = i->k, v;
        int size = BPF_SIZE(code) == BPF_W ? 4 : BPF_SIZE(code) == BPF_H ? 2 : 1;
        switch (BPF_CLASS(code)) {
        case BPF_LD:
            switch (BPF_MODE(code)) {
            case BPF_IMM: A = k; break;
            case BPF_LEN: A = len; break;
            case BPF_MEM: A = M[k]; break;
            case BPF_ABS:
                if (!bpf_load(p, len, c, k, size, &A))
                    return 0;
                break;
            case BPF_IND:
                if (!bpf_load(p, len, c, X + k, size, &A))
                    return 0;
                break;
            default: return 0;
            }
            break;
        case BPF_LDX:
            switch (BPF_MODE(code)) {
            case BPF_IMM: X = k; break;
            case BPF_LEN: X = len; break;
            case BPF_MEM: X = M[k]; break;
            case BPF_MSH:               /* 4 * (p[k] & 0xF): an IP header's length */
                if (!bpf_load(p, len, c, k, 1, &v))
                    return 0;
                X = (v & 0xF) * 4;
                break;
            default: return 0;
            }
            break;
        case BPF_ST:  M[k] = A; break;
        case BPF_STX: M[k] = X; break;
        case BPF_ALU:
            v = BPF_SRC(code) == BPF_X ? X : k;
            switch (BPF_OP(code)) {
            case 0x00: A += v; break;
            case 0x10: A -= v; break;
            case 0x20: A *= v; break;
            case 0x30: if (!v) return 0; A /= v; break;
            case 0x40: A |= v; break;
            case 0x50: A &= v; break;
            case 0x60: A = v < 32 ? A << v : 0; break;
            case 0x70: A = v < 32 ? A >> v : 0; break;
            case 0x80: A = -A; break;
            case 0x90: if (!v) return 0; A %= v; break;
            case 0xA0: A ^= v; break;
            default: return 0;
            }
            break;
        case BPF_JMP: {
            if (BPF_OP(code) == 0x00) { /* JA */
                pc += (int)k;
                break;
            }
            v = BPF_SRC(code) == BPF_X ? X : k;
            int t;
            switch (BPF_OP(code)) {
            case 0x10: t = A == v; break;
            case 0x20: t = A > v; break;
            case 0x30: t = A >= v; break;
            case 0x40: t = (A & v) != 0; break;
            default: return 0;
            }
            pc += t ? i->jt : i->jf;
            break;
        }
        case BPF_RET:
            return BPF_RVAL(code) == BPF_A ? A : BPF_RVAL(code) == BPF_X ? X : k;
        case BPF_MISC:
            if (BPF_OP(code) == 0x00)   /* TAX */
                X = A;
            else                        /* TXA */
                A = X;
            break;
        }
    }
    return 0;
}

/* a program is checked once, when attached, as Linux's sk_chk_filter does */
static int bpf_check(const struct sock_filter_k *f, int n)
{
    if (n < 1 || n > BPF_MAXINSNS)
        return -EINVAL;
    for (int pc = 0; pc < n; pc++) {
        const struct sock_filter_k *i = &f[pc];
        uint16_t code = i->code;
        switch (BPF_CLASS(code)) {
        case BPF_LD:
        case BPF_LDX:
            if (BPF_MODE(code) == BPF_MEM && i->k >= BPF_MEMWORDS)
                return -EINVAL;
            break;
        case BPF_ST:
        case BPF_STX:
            if (i->k >= BPF_MEMWORDS)
                return -EINVAL;
            break;
        case BPF_ALU:
            if ((BPF_OP(code) == 0x30 || BPF_OP(code) == 0x90) && BPF_SRC(code) != BPF_X && !i->k)
                return -EINVAL;
            break;
        case BPF_JMP:
            if (BPF_OP(code) == 0x00) {
                if (i->k >= (uint32_t)(n - pc - 1))
                    return -EINVAL;
            } else if (pc + 1 + i->jt >= n || pc + 1 + i->jf >= n) {
                return -EINVAL;
            }
            break;
        }
    }
    return BPF_CLASS(f[n - 1].code) == BPF_RET ? 0 : -EINVAL;
}

/* SO_ATTACH_FILTER: struct sock_fprog { unsigned short len; struct sock_filter *filter; } */
long sock_attach_filter(struct socket *s, uint64_t val, uint64_t len)
{
    if (len < 16 || !uvm_range_ok(current, val, 16))
        return -EFAULT;
    uint16_t n = *(const uint16_t *)val;
    uint64_t prog = ((const uint64_t *)val)[1];
    if (n < 1 || n > BPF_MAXINSNS)
        return -EINVAL;
    if (!uvm_range_ok(current, prog, (uint64_t)n * sizeof(struct sock_filter_k)))
        return -EFAULT;
    struct sock_filter_k *f = kmalloc((size_t)n * sizeof *f);
    if (!f)
        return -ENOMEM;
    memcpy(f, (const void *)prog, (size_t)n * sizeof *f);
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
    uint32_t keep = bpf_run(s->filter, s->filter_len, p, (uint32_t)len, c);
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

long packet_bind(struct socket *s, uint64_t addr, uint64_t len)
{
    if (len < 12 || !uvm_range_ok(current, addr, len < sizeof(struct sockaddr_ll_k) ? len : sizeof(struct sockaddr_ll_k)))
        return -EINVAL;
    const struct sockaddr_ll_k *sa = (const struct sockaddr_ll_k *)addr;
    if (sa->family != AF_PACKET)
        return -EINVAL;
    if (sa->ifindex && sa->ifindex != IFINDEX_ETH && sa->ifindex != 1)
        return -ENODEV;
    if (sa->ifindex == IFINDEX_ETH && !netif.present)
        return -ENODEV;
    s->ifindex = sa->ifindex;
    if (sa->protocol)
        s->proto = ntohs(sa->protocol);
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

long packet_getname(struct socket *s, uint64_t addr, uint64_t lenp)
{
    if (!uvm_range_ok(current, lenp, 4))
        return -EFAULT;
    struct sockaddr_ll_k sa;
    static const uint8_t none[6];
    put_ll(&sa, (uint16_t)s->proto, s->ifindex, 0, s->ifindex == IFINDEX_ETH ? netif.mac : none);
    uint32_t k = *(uint32_t *)lenp < sizeof sa ? *(uint32_t *)lenp : (uint32_t)sizeof sa;
    if (!uvm_range_ok(current, addr, k))
        return -EFAULT;
    memcpy((void *)addr, &sa, k);
    *(uint32_t *)lenp = 18;
    return 0;
}

/* a frame on eth0, received or (outgoing) sent */
void packet_rx(const uint8_t *frame, size_t len, int outgoing)
{
    if (len < ETH_HLEN)
        return;
    uint16_t type = (uint16_t)(frame[12] << 8 | frame[13]);
    static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    int pkttype = outgoing ? PACKET_OUTGOING :
                  memcmp(frame, bcast, 6) == 0 ? PACKET_BROADCAST :
                  (frame[0] & 1) ? PACKET_MULTICAST :
                  memcmp(frame, netif.mac, 6) == 0 ? PACKET_HOST : PACKET_OTHERHOST;
    struct bpf_ctx c = { type, (uint8_t)pkttype, IFINDEX_ETH };
    for (struct socket *s = sock_first(); s; s = s->next) {
        if (s->domain != AF_PACKET || !s->proto)
            continue;
        if (s->proto != ETH_P_ALL && (s->proto != type || outgoing))
            continue;
        if (s->ifindex && s->ifindex != IFINDEX_ETH)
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
        meta.ifindex = IFINDEX_ETH;
        meta.eproto = type;
        dgram_deliver(s, &meta, p, keep);
    }
}

/* addr: a user struct sockaddr_ll, or 0 */
long packet_send(struct socket *s, const char *buf, uint64_t n, uint64_t addr, uint64_t alen)
{
    int ifindex = s->ifindex;
    uint16_t proto = (uint16_t)s->proto;
    const uint8_t *dst = 0;
    struct sockaddr_ll_k sa;
    if (addr) {
        if (alen < 12 || !uvm_range_ok(current, addr, alen < sizeof sa ? alen : sizeof sa))
            return -EINVAL;
        memset(&sa, 0, sizeof sa);
        memcpy(&sa, (const void *)addr, alen < sizeof sa ? alen : sizeof sa);
        if (sa.family != AF_PACKET)
            return -EINVAL;
        if (sa.ifindex)
            ifindex = sa.ifindex;
        if (sa.protocol)
            proto = ntohs(sa.protocol);
        if (alen >= 12 + 6u)
            dst = sa.addr;
    }
    if (ifindex != IFINDEX_ETH)
        return ifindex ? -ENXIO : -EDESTADDRREQ;
    if (!netif.present)
        return -ENETDOWN;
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
        memcpy(frame + 6, netif.mac, 6);
        frame[12] = (uint8_t)(proto >> 8);
        frame[13] = (uint8_t)proto;
        memcpy(frame + ETH_HLEN, buf, n);
        len = ETH_HLEN + n;
    }
    if (len < 60) {                     /* the minimum frame, padded */
        memset(frame + len, 0, 60 - len);
        len = 60;
    }
    if (eth_output(frame, len) < 0)
        return -ENOBUFS;
    return (long)n;
}

/* ---- raw IP sockets ---- */

/* an IPv4 packet for this host: a copy to each raw socket of its protocol */
void raw_ip_rx(const uint8_t *pkt, size_t len, uint8_t proto, uint32_t src, uint32_t dst)
{
    struct bpf_ctx c = { ETH_P_IP, PACKET_HOST, IFINDEX_ETH };
    for (struct socket *s = sock_first(); s; s = s->next) {
        if (s->domain != AF_INET || s->type != SOCK_RAW || s->proto != proto)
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
    }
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

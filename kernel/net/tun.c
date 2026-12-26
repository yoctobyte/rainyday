/* Rainyday: /dev/net/tun (major 10, minor 200), Linux's way for a process to
   be a network interface. Each open file becomes one interface by
   TUNSETIFF: a TAP (IFF_TAP: Ethernet frames, with a MAC of its own) or a
   TUN (IFF_TUN: bare IPv4 packets, no link layer). What the stack sends
   out of the interface is read from the file, a frame or packet per
   read; what is written to the file is received by the interface. Unless
   IFF_NO_PI, each one is preceded by Linux's 4-byte struct tun_pi (flags,
   then the protocol in network order). The interface goes when its file
   is closed, unless TUNSETPERSIST kept it (ip tuntap add): then its struct
   tun stays with it, without a file, until one attaches by its name (who:
   CAP_NET_ADMIN, or its owner and group: TUNSETOWNER, TUNSETGROUP). A userland network driver uses a
   TAP for the card it drives, as usbhid uses uinput for a keyboard. */
#include <stdint.h>
#include "net.h"
#include "../ns.h"
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../errno.h"
#include "../uaccess.h"
#include "../uabi.h"
#include "../kmalloc.h"
#include "../random.h"
#include "../lib/string.h"

#define IFF_TUN    0x0001
#define IFF_TAP    0x0002
#define IFF_NO_PI  0x1000
#define IFF_ONE_QUEUE 0x2000          /* (ignored, as on Linux: OpenVPN asks for it) */
#define IFF_VNET_HDR  0x4000          /* a virtio_net_hdr before each one (wireguard-go, tailscale) */
#define IFF_TUN_EXCL  0x8000          /* a new one, never one there already */
#define IFF_PERSIST   0x0800          /* (told by TUNGETIFF and sysfs, not asked for) */
#define TUN_PI     4
#define TUN_QUEUE  512                  /* frames waiting to be read (a power of two; Linux's 500); more are dropped */

#define TUNSETIFF      0x400454caUL     /* _IOW('T', 202, int) */
#define TUNSETPERSIST  0x400454cbUL     /* _IOW('T', 203, int) */
#define TUNSETOWNER    0x400454ccUL     /* _IOW('T', 204, int) */
#define TUNSETGROUP    0x400454ceUL     /* _IOW('T', 206, int) */
#define TUNGETFEATURES 0x800454cfUL     /* _IOR('T', 207, unsigned int) */
#define TUNSETOFFLOAD  0x400454d0UL     /* _IOW('T', 208, unsigned int) */
#define TUN_F_CSUM     0x01
#define TUN_F_TSO4     0x02
#define TUN_F_TSO6     0x04
#define TUN_F_TSO_ECN  0x08
#define TUNSETCARRIER  0x400454e2UL     /* _IOW('T', 226, int) */
#define TUNGETIFF      0x800454d2UL     /* _IOR('T', 210, unsigned int) */
#define TUNGETVNETHDRSZ 0x800454d7UL    /* _IOR('T', 215, int) */
#define TUNSETVNETHDRSZ 0x400454d8UL    /* _IOW('T', 216, int) */

struct ifreq_k {                        /* struct ifreq, as far as TUNSETIFF reads it */
    char name[16];
    uint16_t flags;
    uint8_t pad[UWORD == 4 ? 14 : 22];
};

#define NO_ID 0xFFFFFFFFu

struct tun {
    struct netdev *dev;                 /* 0 until TUNSETIFF */
    struct ns *net;                     /* the opener's network namespace: the interface is made there;
                                           0: no file has it (a persistent interface's) */
    int persist;
    uint32_t owner, group;              /* who may attach; NO_ID: not set */
    int flags;                          /* IFF_TUN or IFF_TAP, and IFF_NO_PI, IFF_VNET_HDR */
    int vnet_sz;                        /* the virtio_net_hdr's size (TUNSETVNETHDRSZ; 10) */
    unsigned offload;                   /* TUNSETOFFLOAD's: TUN_F_CSUM, TUN_F_TSO4 (what may be written) */
    unsigned head, tail;                /* the queue: tail - head frames */
    uint8_t *frame[TUN_QUEUE];
    uint16_t len[TUN_QUEUE];
};

int tun_open(struct file **out, int flags)
{
    struct tun *t = kzalloc(sizeof *t);
    struct file *f = t ? file_new(FILE_TUN, flags) : 0;
    if (!f) {
        kfree(t);
        return -ENOMEM;
    }
    t->vnet_sz = 10;
    t->owner = t->group = NO_ID;
    t->net = net_now();
    net_hold(t->net);
    f->priv = t;
    *out = f;
    return 0;
}

static void drain(struct tun *t)
{
    while (t->head != t->tail)
        kfree(t->frame[t->head++ % TUN_QUEUE]);
}

static void carrier(struct netdev *d, int on)
{
    if (d->nocarrier == !on)
        return;
    d->nocarrier = !on;
    vlan_link(d, 0);
    if (d->up)
        nl_link_notice(d, 0);
}

static void dev_end(struct netdev *d)
{
    nl_link_notice(d, 1);
    sysfs_net_remove(d);
    netdev_free(d);
}

void tun_close(struct file *f)
{
    struct tun *t = f->priv;
    struct ns *net = t->net;
    drain(t);
    if (t->dev && t->persist) {         /* the interface stays, without its link */
        t->net = 0;
        carrier(t->dev, 0);
    } else {
        if (t->dev)
            dev_end(t->dev);
        kfree(t);
    }
    net_put(net);
}

/* the namespace it was moved to ended: the interface with it, as Linux */
static void tun_gone(struct netdev *d)
{
    struct tun *t = d->priv;
    t->dev = 0;
    if (!t->net) {                      /* (no file has it) */
        kfree(t);
        return;
    }
    wakeup(t);
    wakeup(&poll_chan);
}

/* the stack's send: queued for the reader */
static int tun_send(struct netdev *d, const void *frame, size_t len)
{
    struct tun *t = d->priv;
    if (!t->net || t->tail - t->head >= TUN_QUEUE) {
        d->tx_dropped++;
        return 0;                       /* (Linux drops too: the reader is behind) */
    }
    uint8_t *copy = kmalloc(len);
    if (!copy) {
        d->tx_dropped++;
        return 0;
    }
    memcpy(copy, frame, len);
    unsigned slot = t->tail++ % TUN_QUEUE;
    t->frame[slot] = copy;
    t->len[slot] = (uint16_t)len;
    d->tx_packets++;
    d->tx_bytes += len;
    wakeup(t);
    wakeup(&poll_chan);
    return 0;
}

long tun_read(struct file *f, void *buf, uint64_t n)
{
    struct tun *t = f->priv;
    if (!t->dev)
        return -EBADFD;
    while (t->head == t->tail) {
        if (f->flags & O_NONBLOCK)
            return -EAGAIN;
        if (sleep_until(t, 0) < 0)
            return -EINTR;
        if (!t->dev)
            return -EBADFD;
    }
    unsigned slot = t->head % TUN_QUEUE;
    /* IFF_VNET_HDR: a header after the tun_pi, all zero: no offload, the
       checksums done (as no offload was taken: TUNSETOFFLOAD) */
    size_t vh = (t->flags & IFF_VNET_HDR) ? (size_t)t->vnet_sz : 0;
    size_t len = t->len[slot], pi = ((t->flags & IFF_NO_PI) ? 0 : TUN_PI) + vh, k = len;
    uint8_t *fr = t->frame[slot];
    if (pi + k > n)
        k = n > pi ? (size_t)n - pi : 0;        /* the rest of it is lost, as on Linux */
    if (pi) {
        if (n < pi)
            return -EINVAL;
        memset((uint8_t *)buf + pi - vh, 0, vh);
        uint16_t proto = (t->flags & IFF_TAP) ? (uint16_t)(fr[12] << 8 | fr[13]) :
                         len && (fr[0] >> 4) == 6 ? ETH_P_IPV6 : ETH_P_IP;
        uint8_t h[TUN_PI] = { pi + len > n ? 1 : 0, 0, (uint8_t)(proto >> 8), (uint8_t)proto };   /* (1: TUN_PKT_STRIP) */
        t->head++;                      /* (taken before the copies: they may sleep) */
        if (pi > vh)
            memcpy(buf, h, TUN_PI);
    } else {
        t->head++;
    }
    memcpy((uint8_t *)buf + pi, fr, k);
    kfree(fr);
    return (long)(pi + k);
}

/* An offloaded packet written to a TUN (TUNSETOFFLOAD took TUN_F_CSUM,
   and TSO4 for GSO): its virtio_net_hdr asks for the checksum from
   csum_start (NEEDS_CSUM), or for the TCP/IPv4 packet to be cut into
   segments of gso_size (wireguard-go coalesces what it decrypts so). Each
   one is made whole here, as Linux's GSO would, and received as
   written. (A write is at most 64 KiB here: a coalesced packet of the
   whole 64 KiB, with its header, would be cut by the write; wireguard-go
   keeps them under it.) */
#define VNET_F_NEEDS_CSUM 1
#define VNET_GSO_TCPV4    1
static long offloaded(struct netdev *d, const uint8_t *hv, const uint8_t *p, size_t len, unsigned off)
{
    static uint8_t seg[ETH_MTU];
    unsigned flags = hv[0], gso = hv[1] & 0x7F;
    unsigned gso_size = (unsigned)(hv[4] | hv[5] << 8);
    unsigned cstart = (unsigned)(hv[6] | hv[7] << 8), coff = (unsigned)(hv[8] | hv[9] << 8);
    if (gso == 0) {                     /* a checksum only */
        if (!(flags & VNET_F_NEEDS_CSUM) || len > ETH_MTU || cstart + coff + 2 > len)
            return -EINVAL;
        memcpy(seg, p, len);
        /* (the field holds the pseudo-header's sum: summed with the rest) */
        uint16_t c = inet_checksum(seg + cstart, len - cstart, 0);
        memcpy(seg + cstart + coff, &c, 2);
        net_rx_l3(d, seg, len);
        return 0;
    }
    if (gso != VNET_GSO_TCPV4 || !(off & TUN_F_TSO4) || len < 40 || (p[0] >> 4) != 4 || p[9] != 6)
        return -EINVAL;
    size_t ihl = (size_t)(p[0] & 15) * 4, thl = len > ihl + 12 ? (size_t)(p[ihl + 12] >> 4) * 4 : 0;
    size_t h = ihl + thl;
    if (ihl < 20 || thl < 20 || h > len || !gso_size || h + gso_size > ETH_MTU)
        return -EINVAL;
    uint32_t seq0 = (uint32_t)p[ihl + 4] << 24 | (uint32_t)p[ihl + 5] << 16 | (uint32_t)p[ihl + 6] << 8 | p[ihl + 7];
    unsigned id0 = (unsigned)(p[4] << 8 | p[5]);
    size_t data = len - h, at = 0;
    for (unsigned i = 0; at < data || (i == 0 && data == 0); i++) {
        size_t m = data - at < gso_size ? data - at : gso_size, sl = h + m;
        memcpy(seg, p, h);
        memcpy(seg + h, p + h + at, m);
        seg[2] = (uint8_t)(sl >> 8); seg[3] = (uint8_t)sl;
        seg[4] = (uint8_t)((id0 + i) >> 8); seg[5] = (uint8_t)(id0 + i);
        seg[10] = seg[11] = 0;
        uint16_t c = inet_checksum(seg, ihl, 0);
        memcpy(seg + 10, &c, 2);
        uint32_t sq = seq0 + (uint32_t)at;
        seg[ihl + 4] = (uint8_t)(sq >> 24); seg[ihl + 5] = (uint8_t)(sq >> 16);
        seg[ihl + 6] = (uint8_t)(sq >> 8); seg[ihl + 7] = (uint8_t)sq;
        if (at + m < data)
            seg[ihl + 13] &= (uint8_t)~0x09;    /* FIN and PSH: the last segment's */
        if (i)
            seg[ihl + 13] &= (uint8_t)~0x80;    /* CWR: the first's */
        seg[ihl + 16] = seg[ihl + 17] = 0;
        size_t tl = sl - ihl;
        uint32_t ps = (uint32_t)(seg[12] << 8 | seg[13]) + (uint32_t)(seg[14] << 8 | seg[15]) +
                      (uint32_t)(seg[16] << 8 | seg[17]) + (uint32_t)(seg[18] << 8 | seg[19]) + 6 + (uint32_t)tl;
        c = inet_checksum(seg + ihl, tl, ps);
        memcpy(seg + ihl + 16, &c, 2);
        net_rx_l3(d, seg, sl);
        at += m;
        if (!data)
            break;
    }
    return 0;
}

/* one frame (TAP) or packet (TUN), received by the interface */
long tun_write(struct file *f, const void *buf, uint64_t n)
{
    struct tun *t = f->priv;
    if (!t->dev)
        return -EBADFD;
    size_t vh = (t->flags & IFF_VNET_HDR) ? (size_t)t->vnet_sz : 0;
    size_t pi = ((t->flags & IFF_NO_PI) ? 0 : TUN_PI) + vh;
    if (n < pi)
        return -EINVAL;
    const uint8_t *hv = (const uint8_t *)buf + pi - vh;
    const uint8_t *p = (const uint8_t *)buf + pi;
    size_t len = (size_t)n - pi;
    struct netdev *d = t->dev;
    if (vh && (hv[0] || hv[1])) {       /* (flags, gso_type) */
        if ((t->flags & IFF_TAP) || !(t->offload & TUN_F_CSUM))
            return -EINVAL;
        if (!d->up) {
            d->rx_dropped++;
            return (long)n;
        }
        long e = offloaded(d, hv, p, len, t->offload);
        return e < 0 ? e : (long)n;
    }
    if (len > (!(t->flags & IFF_TAP) ? ETH_MTU : len < ETH_HLEN ? 0 : eth_max(p, ETH_MTU)))
        return -EINVAL;
    static uint8_t copy[ETH_HLEN + VLAN_HLEN + ETH_MTU];    /* (the stack keeps no pointer into it) */
    memcpy(copy, p, len);
    if (!d->up) {
        d->rx_dropped++;
        return (long)n;
    }
    if (t->flags & IFF_TAP)
        net_rx(d, copy, len);
    else
        net_rx_l3(d, copy, len);
    return (long)n;
}

int tun_poll(struct file *f)
{
    struct tun *t = f->priv;
    if (!t->dev)
        return POLLERR;
    return POLLOUT | (t->head != t->tail ? POLLIN : 0);
}

/* a TAP's address: any, any time (nothing below it filters; as Linux's
   tun, which allows a live change) */
static int tap_set_mac(struct netdev *d, const uint8_t *mac)
{
    (void)d;
    (void)mac;
    return 0;
}

int tun_is(const struct netdev *d)
{
    return d->send == tun_send;
}

/* ip link del */
int tun_del(struct netdev *d)
{
    tun_gone(d);
    dev_end(d);
    return 0;
}

/* sysfs's tun_flags (0), owner (1), group (2); an id not set: -1 */
long long tun_attr(const struct netdev *d, int which)
{
    const struct tun *t = d->priv;
    uint32_t id = which == 1 ? t->owner : t->group;
    return which == 0 ? t->flags | (t->persist ? IFF_PERSIST : 0) : id == NO_ID ? -1 : (long long)id;
}

/* t's file takes a persistent interface that no file has: its state moves
   to t (nobody else looks at the old one) */
static long attach(struct tun *t, struct netdev *d, const struct ifreq_k *r, int kind)
{
    struct tun *old = d->priv;
    if ((r->flags & IFF_TUN_EXCL) && tun_is(d))
        return -EBUSY;
    if (!tun_is(d) || (old->flags & (IFF_TUN | IFF_TAP)) != kind)
        return -EINVAL;
    if (((old->owner != NO_ID && old->owner != current->euid) || (old->group != NO_ID && !in_group(old->group))) &&
        !capable(CAP_NET_ADMIN))
        return -EPERM;
    if (old->net)
        return -EBUSY;                  /* (one file per interface: no multiqueue) */
    t->persist = old->persist;
    t->owner = old->owner;
    t->group = old->group;
    t->flags = r->flags & ~(IFF_ONE_QUEUE | IFF_TUN_EXCL);
    t->dev = d;
    d->priv = t;
    kfree(old);
    carrier(d, 1);
    return 0;
}

/* the interface: name from the request ("" or ending in %d: the lowest
   free number), IFF_TUN or IFF_TAP */
static long set_iff_in(struct tun *t, struct ifreq_k *r)
{
    if (t->dev)
        return -EINVAL;                 /* (one interface per file) */
    int kind = r->flags & (IFF_TUN | IFF_TAP);
    if ((kind != IFF_TUN && kind != IFF_TAP) || (r->flags & ~(IFF_TUN | IFF_TAP | IFF_NO_PI | IFF_ONE_QUEUE | IFF_VNET_HDR | IFF_TUN_EXCL)))
        return -EINVAL;
    char want[16], name[16];
    memcpy(want, r->name, 15);
    want[15] = 0;
    struct netdev *there = want[0] ? netdev_by_name(want) : 0;
    if (there)
        return attach(t, there, r, kind);
    if (!capable(CAP_NET_ADMIN))
        return -EPERM;
    if (!want[0])
        memcpy(want, kind == IFF_TAP ? "tap%d" : "tun%d", 6);
    long err = netdev_name(want, name);
    if (err)
        return err == -ENFILE ? -ENOSPC : err;
    if (strcmp(name, "lo") == 0)
        return -EINVAL;
    if (netdev_by_name(name))
        return -EBUSY;
    struct netdev *d = netdev_new_in(t->net, "tun");
    if (!d)
        return -ENOSPC;
    memcpy(d->name, name, sizeof d->name);
    if (kind == IFF_TAP) {
        random_bytes(d->mac, 6);
        d->mac[0] = (uint8_t)((d->mac[0] & 0xFE) | 0x02);  /* unicast, locally administered */
    } else {
        d->l3 = 1;
    }
    d->send = tun_send;
    if (kind == IFF_TAP)
        d->set_mac = tap_set_mac;
    d->priv = t;
    d->gone = tun_gone;
    t->dev = d;
    t->flags = r->flags & ~(IFF_ONE_QUEUE | IFF_TUN_EXCL);
    sysfs_net_add(d);
    memcpy(r->name, d->name, 16);
    return 0;
}

static long set_iff(struct tun *t, struct ifreq_k *r)
{
    struct ns *was = net_ctx;
    net_ctx = t->net;                   /* (its names; nothing in there sleeps) */
    long e = set_iff_in(t, r);
    net_ctx = was;
    return e;
}

long tun_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    struct tun *t = f->priv;
    switch (req) {
    case TUNSETIFF: {
        struct ifreq_k r;
        if (copy_from_user(&r, arg, sizeof r))
            return -EFAULT;
        long e = set_iff(t, &r);
        return e ? e : copy_to_user(arg, &r, sizeof r);
    }
    case TUNGETIFF: {
        if (!t->dev)
            return -EBADFD;
        struct ifreq_k r;
        memset(&r, 0, sizeof r);
        memcpy(r.name, t->dev->name, 16);
        r.flags = (uint16_t)tun_attr(t->dev, 0);
        return copy_to_user(arg, &r, sizeof r);
    }
    case TUNGETFEATURES: {
        uint32_t feat = IFF_TUN | IFF_TAP | IFF_NO_PI | IFF_ONE_QUEUE | IFF_VNET_HDR;
        return put_user(feat, arg);
    }
    case TUNGETVNETHDRSZ: {
        int32_t sz = t->vnet_sz;
        return put_user(sz, arg);
    }
    case TUNSETVNETHDRSZ: {
        int32_t sz;
        if (get_user(sz, arg))
            return -EFAULT;
        if (sz < 10 || sz > 64)
            return -EINVAL;
        t->vnet_sz = sz;
        return 0;
    }
    case TUNSETPERSIST:
        if (!t->dev)
            return -EBADFD;
        t->persist = arg != 0;
        return 0;
    case TUNSETOWNER:
    case TUNSETGROUP:
        if (!t->dev)
            return -EBADFD;
        if ((uint32_t)arg == NO_ID)
            return -EINVAL;
        *(req == TUNSETOWNER ? &t->owner : &t->group) = (uint32_t)arg;
        return 0;
    case TUNSETOFFLOAD:
        /* what the process may write: checksums left to do, TCP/IPv4 to
           cut (TSO6 taken too, for wireguard-go's set, though no IPv6
           comes); UDP's (USO) not. What is read is always whole. */
        if (arg & ~(unsigned long)(TUN_F_CSUM | TUN_F_TSO4 | TUN_F_TSO6 | TUN_F_TSO_ECN) ||
            ((arg & (TUN_F_TSO4 | TUN_F_TSO6 | TUN_F_TSO_ECN)) && !(arg & TUN_F_CSUM)))
            return -EINVAL;
        t->offload = (unsigned)arg;
        return 0;
    case TUNSETCARRIER: {               /* the link, as the process behind it knows it */
        if (!t->dev)
            return -EBADFD;
        int32_t on;
        if (get_user(on, arg))
            return -EFAULT;
        if (!t->dev)
            return -EBADFD;             /* (gone while the argument was read) */
        carrier(t->dev, on != 0);
        return 0;
    }
    }
    return -ENOTTY;
}

/* /dev/net/tun: anyone may open it (as on Linux); making an interface
   needs CAP_NET_ADMIN */
void tun_make_node(void)
{
    struct inode *ip, *dev = mount_devroot();
    fs_create(fs_ipath(dev), "net", S_IFDIR | 0755, &ip);
    fs_mknod(fs_ipath(dev), "net/tun", S_IFCHR | 0666, DEV_TUN);
}

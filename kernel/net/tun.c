/* Rainyday: /dev/net/tun (major 10, minor 200), Linux's way for a process to
   be a network interface. Each open file becomes one interface by
   TUNSETIFF: a TAP (IFF_TAP: Ethernet frames, with a MAC of its own) or a
   TUN (IFF_TUN: bare IPv4 packets, no link layer). What the stack sends
   out of the interface is read from the file, a frame or packet per
   read; what is written to the file is received by the interface. Unless
   IFF_NO_PI, each one is preceded by Linux's 4-byte struct tun_pi (flags,
   then the protocol in network order). The interface goes when its file
   is closed (no persistent interfaces). A userland network driver uses a
   TAP for the card it drives, as usbhid uses uinput for a keyboard. */
#include <stdint.h>
#include "net.h"
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../errno.h"
#include "../uaccess.h"
#include "../kmalloc.h"
#include "../random.h"
#include "../lib/string.h"

#define IFF_TUN    0x0001
#define IFF_TAP    0x0002
#define IFF_NO_PI  0x1000
#define IFF_ONE_QUEUE 0x2000          /* (ignored, as on Linux: OpenVPN asks for it) */
#define IFF_VNET_HDR  0x4000          /* a virtio_net_hdr before each one (wireguard-go, tailscale) */
#define TUN_PI     4
#define TUN_QUEUE  64                   /* frames waiting to be read; more are dropped */

#define TUNSETIFF      0x400454caUL     /* _IOW('T', 202, int) */
#define TUNSETPERSIST  0x400454cbUL     /* _IOW('T', 203, int) */
#define TUNGETFEATURES 0x800454cfUL     /* _IOR('T', 207, unsigned int) */
#define TUNSETOFFLOAD  0x400454d0UL     /* _IOW('T', 208, unsigned int) */
#define TUNSETCARRIER  0x400454e2UL     /* _IOW('T', 226, int) */
#define TUNGETIFF      0x800454d2UL     /* _IOR('T', 210, unsigned int) */
#define TUNGETVNETHDRSZ 0x800454d7UL    /* _IOR('T', 215, int) */
#define TUNSETVNETHDRSZ 0x400454d8UL    /* _IOW('T', 216, int) */

struct ifreq_k {                        /* struct ifreq, as far as TUNSETIFF reads it */
    char name[16];
    uint16_t flags;
    uint8_t pad[22];
};

struct tun {
    struct netdev *dev;                 /* 0 until TUNSETIFF */
    int flags;                          /* IFF_TUN or IFF_TAP, and IFF_NO_PI, IFF_VNET_HDR */
    int vnet_sz;                        /* the virtio_net_hdr's size (TUNSETVNETHDRSZ; 10) */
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
    f->priv = t;
    *out = f;
    return 0;
}

static void drain(struct tun *t)
{
    while (t->head != t->tail)
        kfree(t->frame[t->head++ % TUN_QUEUE]);
}

void tun_close(struct file *f)
{
    struct tun *t = f->priv;
    if (t->dev) {
        sysfs_net_remove(t->dev);
        netdev_free(t->dev);
    }
    drain(t);
    kfree(t);
}

/* the stack's send: queued for the reader */
static int tun_send(struct netdev *d, const void *frame, size_t len)
{
    struct tun *t = d->priv;
    if (t->tail - t->head >= TUN_QUEUE) {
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
        uint16_t proto = (t->flags & IFF_TAP) ? (uint16_t)(fr[12] << 8 | fr[13]) : ETH_P_IP;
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
    if (vh && (hv[0] || hv[1]))         /* (flags, gso_type: no offload was offered) */
        return -EINVAL;
    const uint8_t *p = (const uint8_t *)buf + pi;
    size_t len = (size_t)n - pi;
    if (len > (t->flags & IFF_TAP ? ETH_HLEN : 0) + ETH_MTU)
        return -EINVAL;
    static uint8_t copy[ETH_HLEN + ETH_MTU];    /* (the stack keeps no pointer into it) */
    memcpy(copy, p, len);
    struct netdev *d = t->dev;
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

/* the interface: name from the request ("" or ending in %d: the lowest
   free number), IFF_TUN or IFF_TAP */
static long set_iff(struct tun *t, struct ifreq_k *r)
{
    if (t->dev)
        return -EINVAL;                 /* (one interface per file) */
    if (!capable(CAP_NET_ADMIN) || !net_in_first())
        return -EPERM;                  /* (devices are the first namespace's: one made from
                                           another was the host's, the second audit) */
    int kind = r->flags & (IFF_TUN | IFF_TAP);
    if ((kind != IFF_TUN && kind != IFF_TAP) || (r->flags & ~(IFF_TUN | IFF_TAP | IFF_NO_PI | IFF_ONE_QUEUE | IFF_VNET_HDR)))
        return -EINVAL;
    char want[16], name[16];
    memcpy(want, r->name, 15);
    want[15] = 0;
    if (!want[0])
        memcpy(want, kind == IFF_TAP ? "tap%d" : "tun%d", 6);
    long err = netdev_name(want, name);
    if (err)
        return err == -ENFILE ? -ENOSPC : err;
    if (strcmp(name, "lo") == 0)
        return -EINVAL;
    if (netdev_by_name(name))
        return -EBUSY;                  /* (Linux would attach to a persistent one; there are none) */
    struct netdev *d = netdev_new("tun");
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
    t->dev = d;
    t->flags = r->flags & ~IFF_ONE_QUEUE;
    sysfs_net_add(d);
    memcpy(r->name, d->name, 16);
    return 0;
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
        r.flags = (uint16_t)t->flags;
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
    case TUNSETPERSIST:                 /* off is what there is */
        return arg ? -EINVAL : 0;
    case TUNSETOFFLOAD:                 /* none offered: whole, checksummed frames */
        return arg ? -EINVAL : 0;
    case TUNSETCARRIER: {               /* the link, as the process behind it knows it */
        if (!t->dev)
            return -EBADFD;
        int32_t on;
        if (get_user(on, arg))
            return -EFAULT;
        t->dev->nocarrier = on == 0;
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

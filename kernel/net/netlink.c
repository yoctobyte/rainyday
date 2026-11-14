/* Gibux: netlink (NETLINK_ROUTE), what ip(8) speaks. Requests are
   answered at once, into the socket's receive queue: the interfaces (lo
   and eth0), their IPv4 addresses and the routes, as dumps; and the
   changes a system makes at boot -- an address, the interface up or down,
   the default route -- for root. Also the older interface ioctls
   (ifconfig, route) and /proc/net/dev and /proc/net/route. */
#include <stdint.h>
#include "net.h"
#include "socket.h"
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../errno.h"
#include "../kprintf.h"
#include "../kmalloc.h"
#include "../lib/string.h"

/* message types and flags */
#define NLMSG_NOOP  1
#define NLMSG_ERROR 2
#define NLMSG_DONE  3
#define NLM_F_REQUEST 0x01
#define NLM_F_MULTI   0x02
#define NLM_F_ACK     0x04
#define NLM_F_DUMP    0x300
#define RTM_NEWLINK 16
#define RTM_DELLINK 17
#define RTM_GETLINK 18
#define RTM_SETLINK 19
#define RTM_NEWADDR 20
#define RTM_DELADDR 21
#define RTM_GETADDR 22
#define RTM_NEWROUTE 24
#define RTM_DELROUTE 25
#define RTM_GETROUTE 26
#define RTM_GETNEIGH 30
#define RTM_GETRULE 34
#define RTM_GETQDISC 38

/* attributes */
#define IFLA_ADDRESS 1
#define IFLA_BROADCAST 2
#define IFLA_IFNAME 3
#define IFLA_MTU 4
#define IFLA_QDISC 6
#define IFLA_STATS 7
#define IFLA_TXQLEN 13
#define IFLA_OPERSTATE 16
#define IFLA_LINKMODE 17
#define IFLA_STATS64 23
#define IFA_ADDRESS 1
#define IFA_LOCAL 2
#define IFA_LABEL 3
#define IFA_BROADCAST 4
#define RTA_DST 1
#define RTA_OIF 4
#define RTA_GATEWAY 5
#define RTA_PREFSRC 7
#define RTA_TABLE 15

/* interface flags */
#define IFF_UP 0x1
#define IFF_BROADCAST 0x2
#define IFF_LOOPBACK 0x8
#define IFF_RUNNING 0x40
#define IFF_MULTICAST 0x1000
#define IFF_LOWER_UP 0x10000

#define ARPHRD_ETHER 1
#define ARPHRD_LOOPBACK 772
#define LO_INDEX 1
#define ETH_INDEX 2

struct nlmsghdr {
    uint32_t len;
    uint16_t type, flags;
    uint32_t seq, pid;
};

struct ifinfomsg {
    uint8_t family, pad;
    uint16_t type;
    int32_t index;
    uint32_t flags, change;
};

struct ifaddrmsg {
    uint8_t family, prefixlen, flags, scope;
    uint32_t index;
};

struct rtmsg {
    uint8_t family, dst_len, src_len, tos, table, protocol, scope, type;
    uint32_t flags;
};

struct rtattr {
    uint16_t len, type;
};

#define ALIGN4(n) (((n) + 3u) & ~3u)

/* ---- the reply being built: whole datagrams of up to 4 KiB ---- */

struct out {
    struct socket *s;
    uint8_t buf[4096];
    uint32_t len, msg;                  /* the message being built starts at msg */
    uint32_t seq, pid;
};

static void flush(struct out *o)
{
    if (o->len)
        udp_deliver(o->s, 0, 0, o->buf, o->len);
    o->len = 0;
}

static void *begin(struct out *o, uint16_t type, uint16_t flags, uint32_t body)
{
    if (o->len + sizeof(struct nlmsghdr) + body + 512 > sizeof o->buf)
        flush(o);
    o->msg = o->len;
    struct nlmsghdr *h = (struct nlmsghdr *)(o->buf + o->len);
    memset(h, 0, sizeof *h + body);
    h->type = type;
    h->flags = flags;
    h->seq = o->seq;
    h->pid = o->pid;
    o->len += (uint32_t)sizeof *h + ALIGN4(body);
    return h + 1;
}

static void attr(struct out *o, uint16_t type, const void *data, uint32_t n)
{
    struct rtattr *a = (struct rtattr *)(o->buf + o->len);
    a->len = (uint16_t)(sizeof *a + n);
    a->type = type;
    memcpy(a + 1, data, n);
    memset((uint8_t *)(a + 1) + n, 0, ALIGN4(sizeof *a + n) - sizeof *a - n);
    o->len += ALIGN4(sizeof *a + n);
}

static void attr32(struct out *o, uint16_t type, uint32_t v)
{
    attr(o, type, &v, 4);
}

static void attr_ip(struct out *o, uint16_t type, uint32_t ip)    /* host order in */
{
    attr32(o, type, htonl(ip));
}

static void end(struct out *o)
{
    ((struct nlmsghdr *)(o->buf + o->msg))->len = o->len - o->msg;
}

static void reply_error(struct out *o, const struct nlmsghdr *req, int err)
{
    /* NLM_F_CAPPED: only the request's header comes back */
    int32_t *e = begin(o, NLMSG_ERROR, 0x100, 4 + sizeof(struct nlmsghdr));
    e[0] = err;
    memcpy(e + 1, req, sizeof *req);
    end(o);
}

static void done(struct out *o)
{
    int32_t *v = begin(o, NLMSG_DONE, NLM_F_MULTI, 4);
    *v = 0;
    end(o);
}

/* ---- what there is ---- */

static int eth_present(void)
{
    return netif.present;
}

static int prefix_len(uint32_t mask)
{
    int n = 0;
    while (n < 32 && (mask & (0x80000000u >> n)))
        n++;
    return n;
}

static void link_msg(struct out *o, int index, uint16_t flags)
{
    struct ifinfomsg *i = begin(o, RTM_NEWLINK, flags, sizeof *i);
    int lo = index == LO_INDEX;
    i->type = lo ? ARPHRD_LOOPBACK : ARPHRD_ETHER;
    i->index = index;
    i->flags = lo ? IFF_LOOPBACK | (netif.lo_up ? IFF_UP | IFF_RUNNING | IFF_LOWER_UP : 0)
                  : IFF_BROADCAST | IFF_MULTICAST |
                    (netif.up ? IFF_UP | IFF_RUNNING | IFF_LOWER_UP : 0);
    i->change = 0xFFFFFFFFu;
    attr(o, IFLA_IFNAME, lo ? "lo" : "eth0", lo ? 3 : 5);
    attr32(o, IFLA_TXQLEN, lo ? 1000 : 1000);
    uint8_t operstate = lo ? (netif.lo_up ? 0 /* unknown */ : 2) : netif.up ? 6 /* up */ : 2 /* down */;
    attr(o, IFLA_OPERSTATE, &operstate, 1);
    uint8_t linkmode = 0;
    attr(o, IFLA_LINKMODE, &linkmode, 1);
    attr32(o, IFLA_MTU, lo ? 65536 : ETH_MTU);
    attr(o, IFLA_QDISC, lo ? "noqueue" : "pfifo_fast", lo ? 8 : 11);
    uint8_t mac[6] = { 0 }, bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    attr(o, IFLA_ADDRESS, lo ? mac : netif.mac, 6);
    attr(o, IFLA_BROADCAST, lo ? mac : bcast, 6);
    uint64_t st[24];
    memset(st, 0, sizeof st);
    if (!lo) {
        st[0] = netif.rx_packets;
        st[1] = netif.tx_packets;
        st[2] = netif.rx_bytes;
        st[3] = netif.tx_bytes;
    }
    attr(o, IFLA_STATS64, st, sizeof st);
    uint32_t st32[24];
    for (int k = 0; k < 24; k++)
        st32[k] = (uint32_t)st[k];
    attr(o, IFLA_STATS, st32, sizeof st32);
    end(o);
}

static void addr_msg(struct out *o, int index, uint16_t flags)
{
    int lo = index == LO_INDEX;
    uint32_t ip = lo ? IP4(127, 0, 0, 1) : netif.ip, mask = lo ? IP4(255, 0, 0, 0) : netif.mask;
    struct ifaddrmsg *a = begin(o, RTM_NEWADDR, flags, sizeof *a);
    a->family = AF_INET;
    a->prefixlen = (uint8_t)prefix_len(mask);
    a->flags = 0x80;                    /* IFA_F_PERMANENT */
    a->scope = lo ? 254 /* host */ : 0 /* universe */;
    a->index = (uint32_t)index;
    attr_ip(o, IFA_ADDRESS, ip);
    attr_ip(o, IFA_LOCAL, ip);
    if (!lo)
        attr_ip(o, IFA_BROADCAST, ip | ~mask);
    attr(o, IFA_LABEL, lo ? "lo" : "eth0", lo ? 3 : 5);
    end(o);
}

static void route_msg(struct out *o, uint32_t dst, int dst_len, uint32_t gw, uint16_t flags)
{
    struct rtmsg *r = begin(o, RTM_NEWROUTE, flags, sizeof *r);
    r->family = AF_INET;
    r->dst_len = (uint8_t)dst_len;
    r->table = 254;                     /* main */
    r->protocol = gw ? 4 /* static */ : 2 /* kernel */;
    r->scope = gw ? 0 : 253;            /* universe : link */
    r->type = 1;                        /* unicast */
    attr32(o, RTA_TABLE, 254);
    if (dst_len)
        attr_ip(o, RTA_DST, dst);
    if (gw)
        attr_ip(o, RTA_GATEWAY, gw);
    else
        attr_ip(o, RTA_PREFSRC, netif.ip);
    attr32(o, RTA_OIF, ETH_INDEX);
    end(o);
}

static void dump(struct out *o, uint16_t type, uint8_t family)
{
    int eth = eth_present();
    switch (type) {
    case RTM_GETLINK:
        link_msg(o, LO_INDEX, NLM_F_MULTI);
        if (eth)
            link_msg(o, ETH_INDEX, NLM_F_MULTI);
        break;
    case RTM_GETADDR:
        if (family && family != AF_INET)
            break;
        if (netif.lo_addr)
            addr_msg(o, LO_INDEX, NLM_F_MULTI);
        if (eth && netif.ip)
            addr_msg(o, ETH_INDEX, NLM_F_MULTI);
        break;
    case RTM_GETROUTE:
        if ((family && family != AF_INET) || !eth || !netif.up)
            break;
        if (netif.gw)
            route_msg(o, 0, 0, netif.gw, NLM_F_MULTI);
        if (netif.ip)
            route_msg(o, netif.ip & netif.mask, prefix_len(netif.mask), 0, NLM_F_MULTI);
        break;
    }
    done(o);
}

/* the attribute type in a request's attributes, or 0 */
static const void *find_attr(const struct nlmsghdr *h, uint32_t body, uint16_t type)
{
    uint32_t off = (uint32_t)sizeof *h + ALIGN4(body);
    while (off + sizeof(struct rtattr) <= h->len) {
        const struct rtattr *a = (const struct rtattr *)((const uint8_t *)h + off);
        if (a->len < sizeof *a || off + a->len > h->len)
            break;
        if (a->type == type)
            return a + 1;
        off += ALIGN4(a->len);
    }
    return 0;
}

static uint32_t mask_of(int len)
{
    return len <= 0 ? 0 : len >= 32 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> len);
}

/* a change; 0 or a negative errno */
static int change(const struct nlmsghdr *h)
{
    if (!capable(CAP_NET_ADMIN))
        return -EPERM;
    switch (h->type) {
    case RTM_NEWLINK:
    case RTM_SETLINK: {
        if (h->len < sizeof *h + sizeof(struct ifinfomsg))
            return -EINVAL;
        const struct ifinfomsg *i = (const void *)(h + 1);
        if (i->index == LO_INDEX) {
            if (i->change & IFF_UP || i->change == 0)
                lo_set_up(i->flags & IFF_UP);
            return 0;
        }
        if (i->index != ETH_INDEX || !eth_present())
            return -ENODEV;
        if (i->change & IFF_UP || i->change == 0)
            netif.up = (i->flags & IFF_UP) != 0;
        return 0;
    }
    case RTM_NEWADDR:
    case RTM_DELADDR: {
        if (h->len < sizeof *h + sizeof(struct ifaddrmsg))
            return -EINVAL;
        const struct ifaddrmsg *a = (const void *)(h + 1);
        if (a->family != AF_INET)
            return -EAFNOSUPPORT;
        const uint32_t *v = find_attr(h, sizeof *a, IFA_LOCAL);
        if (!v)
            v = find_attr(h, sizeof *a, IFA_ADDRESS);
        if (a->index == LO_INDEX) {
            if (v && ntohl(*v) != IP4(127, 0, 0, 1))
                return h->type == RTM_NEWADDR ? -EOPNOTSUPP : -EADDRNOTAVAIL;
            if (h->type == RTM_NEWADDR && netif.lo_addr)
                return -EEXIST;
            if (h->type == RTM_DELADDR && !netif.lo_addr)
                return -EADDRNOTAVAIL;
            netif.lo_addr = h->type == RTM_NEWADDR;
            return 0;
        }
        if (a->index != ETH_INDEX || !eth_present())
            return -ENODEV;
        if (h->type == RTM_DELADDR) {
            if (v && ntohl(*v) != netif.ip)
                return -EADDRNOTAVAIL;
            netif.ip = 0;
            return 0;
        }
        if (!v)
            return -EINVAL;
        netif.ip = ntohl(*v);
        netif.mask = mask_of(a->prefixlen);
        return 0;
    }
    case RTM_NEWROUTE:
    case RTM_DELROUTE: {
        if (h->len < sizeof *h + sizeof(struct rtmsg))
            return -EINVAL;
        const struct rtmsg *r = (const void *)(h + 1);
        if (r->family != AF_INET)
            return -EAFNOSUPPORT;
        if (r->dst_len != 0)
            return 0;                   /* the subnet's route is the address's */
        const uint32_t *gw = find_attr(h, sizeof *r, RTA_GATEWAY);
        if (h->type == RTM_DELROUTE) {
            netif.gw = 0;
            return 0;
        }
        if (!gw)
            return -EINVAL;
        netif.gw = ntohl(*gw);
        return 0;
    }
    }
    return -EOPNOTSUPP;
}

/* a request (one or more messages) sent to the kernel */
long nl_send(struct socket *s, const char *buf, uint64_t n)
{
    struct out *o = kmalloc(sizeof *o);
    if (!o)
        return -ENOMEM;
    o->s = s;
    o->len = 0;
    o->pid = s->lip;                    /* the socket's netlink port id */
    uint64_t off = 0;
    while (off + sizeof(struct nlmsghdr) <= n) {
        const struct nlmsghdr *h = (const struct nlmsghdr *)(buf + off);
        if (h->len < sizeof *h || off + h->len > n)
            break;
        o->seq = h->seq;
        if (h->flags & NLM_F_REQUEST) {
            uint8_t family = h->len > sizeof *h ? *(const uint8_t *)(h + 1) : 0;
            switch (h->type) {
            case RTM_GETLINK:
            case RTM_GETADDR:
            case RTM_GETROUTE:
                if (h->flags & NLM_F_DUMP) {
                    dump(o, h->type, family);
                } else if (h->type == RTM_GETLINK && h->len >= sizeof *h + sizeof(struct ifinfomsg)) {
                    int index = ((const struct ifinfomsg *)(h + 1))->index;
                    const char *name = find_attr(h, sizeof(struct ifinfomsg), IFLA_IFNAME);
                    if (name && strcmp(name, "lo") == 0)
                        index = LO_INDEX;
                    else if (name && strcmp(name, "eth0") == 0)
                        index = ETH_INDEX;
                    if (index == LO_INDEX || (index == ETH_INDEX && eth_present()))
                        link_msg(o, index, 0);
                    else
                        reply_error(o, h, -ENODEV);
                } else {
                    reply_error(o, h, -EOPNOTSUPP);
                }
                break;
            case RTM_GETNEIGH:
            case RTM_GETRULE:
            case RTM_GETQDISC:
                if (h->flags & NLM_F_DUMP)
                    done(o);            /* none to show */
                else
                    reply_error(o, h, -EOPNOTSUPP);
                break;
            case NLMSG_NOOP:
                break;
            default: {
                int err = change(h);
                if (err || (h->flags & NLM_F_ACK))
                    reply_error(o, h, err);
            }
            }
        }
        off += ALIGN4(h->len);
    }
    flush(o);
    kfree(o);
    return (long)n;
}

/* ---- the interface ioctls (ifconfig, route) ---- */

#define SIOCADDRT     0x890B
#define SIOCDELRT     0x890C
#define SIOCGIFNAME   0x8910
#define SIOCGIFCONF   0x8912
#define SIOCGIFFLAGS  0x8913
#define SIOCSIFFLAGS  0x8914
#define SIOCGIFADDR   0x8915
#define SIOCSIFADDR   0x8916
#define SIOCGIFBRDADDR 0x8919
#define SIOCSIFBRDADDR 0x891A
#define SIOCGIFNETMASK 0x891B
#define SIOCSIFNETMASK 0x891C
#define SIOCGIFMETRIC 0x891D
#define SIOCGIFMTU    0x8921
#define SIOCGIFHWADDR 0x8927
#define SIOCGIFINDEX  0x8933
#define SIOCGIFTXQLEN 0x8942
#define SIOCGIFMAP    0x8970

struct ifreq_k {
    char name[16];
    union {
        struct sockaddr_in_k addr;
        struct { uint16_t family; uint8_t data[14]; } hw;
        int16_t flags;
        int32_t ivalue;
        uint8_t raw[24];
    } u;
};

/* struct rtentry, the parts route uses */
struct rtentry_k {
    uint64_t pad1;
    struct sockaddr_in_k dst, gateway, genmask;
    uint16_t flags;
};

static int if_index(const char *name)
{
    if (strcmp(name, "lo") == 0)
        return LO_INDEX;
    if (strcmp(name, "eth0") == 0 && eth_present())
        return ETH_INDEX;
    return 0;
}

static void put_in(struct sockaddr_in_k *sa, uint32_t ip)
{
    memset(sa, 0, sizeof *sa);
    sa->family = AF_INET;
    sa->addr = htonl(ip);
}

long net_ioctl(uint64_t req, unsigned long arg)
{
    if (req == SIOCGIFCONF) {
        struct { int32_t len, pad; uint64_t buf; } *c = (void *)arg;
        if (!uvm_range_ok(current, arg, 16))
            return -EFAULT;
        int n = (netif.lo_addr ? 1 : 0) + (eth_present() && netif.ip ? 1 : 0);
        if (!c->buf) {
            c->len = n * (int32_t)sizeof(struct ifreq_k);
            return 0;
        }
        int fit = c->len / (int)sizeof(struct ifreq_k);
        if (fit > n)
            fit = n;
        if (!uvm_range_ok(current, c->buf, (uint64_t)fit * sizeof(struct ifreq_k)))
            return -EFAULT;
        struct ifreq_k *r = (struct ifreq_k *)c->buf;
        for (int k = 0; k < fit; k++) {   /* the interfaces with an address */
            int is_lo = k == 0 && netif.lo_addr;
            memset(&r[k], 0, sizeof r[k]);
            memcpy(r[k].name, is_lo ? "lo" : "eth0", is_lo ? 3 : 5);
            put_in(&r[k].u.addr, is_lo ? IP4(127, 0, 0, 1) : netif.ip);
        }
        c->len = fit * (int32_t)sizeof(struct ifreq_k);
        return 0;
    }
    if (req == SIOCADDRT || req == SIOCDELRT) {
        if (!uvm_range_ok(current, arg, sizeof(struct rtentry_k)))
            return -EFAULT;
        if (!capable(CAP_NET_ADMIN))
            return -EPERM;
        struct rtentry_k *rt = (struct rtentry_k *)arg;
        if (rt->dst.addr != 0)
            return 0;                   /* only the default route is kept */
        netif.gw = req == SIOCADDRT ? ntohl(rt->gateway.addr) : 0;
        return 0;
    }
    if (!uvm_range_ok(current, arg, sizeof(struct ifreq_k)))
        return -EFAULT;
    struct ifreq_k *r = (struct ifreq_k *)arg;
    if (req == SIOCGIFNAME) {
        int idx = r->u.ivalue;
        if (idx != LO_INDEX && !(idx == ETH_INDEX && eth_present()))
            return -ENODEV;
        memcpy(r->name, idx == LO_INDEX ? "lo" : "eth0", idx == LO_INDEX ? 3 : 5);
        return 0;
    }
    r->name[15] = 0;
    int idx = if_index(r->name);
    if (!idx)
        return -ENODEV;
    int lo = idx == LO_INDEX;
    uint32_t ip = lo ? (netif.lo_addr ? IP4(127, 0, 0, 1) : 0) : netif.ip;
    uint32_t mask = lo ? IP4(255, 0, 0, 0) : netif.mask;
    switch (req) {
    case SIOCGIFFLAGS:
        r->u.flags = (int16_t)(lo ? IFF_LOOPBACK | (netif.lo_up ? IFF_UP | IFF_RUNNING : 0)
                                  : IFF_BROADCAST | IFF_MULTICAST | (netif.up ? IFF_UP | IFF_RUNNING : 0));
        return 0;
    case SIOCGIFADDR:    put_in(&r->u.addr, ip); return ip ? 0 : -EADDRNOTAVAIL;
    case SIOCGIFNETMASK: put_in(&r->u.addr, mask); return 0;
    case SIOCGIFBRDADDR: put_in(&r->u.addr, lo ? 0 : ip | ~mask); return 0;
    case SIOCGIFMTU:     r->u.ivalue = lo ? 65536 : ETH_MTU; return 0;
    case SIOCGIFINDEX:   r->u.ivalue = idx; return 0;
    case SIOCGIFMETRIC:  r->u.ivalue = 0; return 0;
    case SIOCGIFTXQLEN:  r->u.ivalue = 1000; return 0;
    case SIOCGIFMAP:     memset(r->u.raw, 0, sizeof r->u.raw); return 0;
    case SIOCGIFHWADDR:
        memset(&r->u.hw, 0, sizeof r->u.hw);
        r->u.hw.family = lo ? ARPHRD_LOOPBACK : ARPHRD_ETHER;
        if (!lo)
            memcpy(r->u.hw.data, netif.mac, 6);
        return 0;
    case SIOCSIFFLAGS:
    case SIOCSIFADDR:
    case SIOCSIFNETMASK:
    case SIOCSIFBRDADDR:
        if (!capable(CAP_NET_ADMIN))
            return -EPERM;
        if (lo) {
            if (req == SIOCSIFFLAGS)
                lo_set_up(r->u.flags & IFF_UP);
            else if (req == SIOCSIFADDR)
                netif.lo_addr = ntohl(r->u.addr.addr) == IP4(127, 0, 0, 1);
            return 0;
        }
        if (req == SIOCSIFFLAGS)
            netif.up = (r->u.flags & IFF_UP) != 0;
        else if (req == SIOCSIFADDR)
            netif.ip = ntohl(r->u.addr.addr);
        else if (req == SIOCSIFNETMASK)
            netif.mask = ntohl(r->u.addr.addr);
        return 0;
    }
    return -ENOTTY;
}

/* ---- /proc/net ---- */

long net_proc_dev(char *buf, size_t n)
{
    long len = 0;
    len += ksnprintf(buf + len, n - (size_t)len,
                     "Inter-|   Receive                                                |  Transmit\n"
                     " face |bytes    packets errs drop fifo frame compressed multicast|"
                     "bytes    packets errs drop fifo colls carrier compressed\n");
    if (len < (long)n)
        len += ksnprintf(buf + len, n - (size_t)len,
                         "    lo: %7d %7d    0    0    0     0          0         0 "
                         "%8d %7d    0    0    0     0       0          0\n", 0, 0, 0, 0);
    if (eth_present() && len < (long)n)
        len += ksnprintf(buf + len, n - (size_t)len,
                         "  eth0: %7llu %7llu    0    0    0     0          0         0 "
                         "%8llu %7llu    0    0    0     0       0          0\n",
                         netif.rx_bytes, netif.rx_packets, netif.tx_bytes, netif.tx_packets);
    return len < (long)n ? len : (long)n;
}

long net_proc_route(char *buf, size_t n)
{
    long len = ksnprintf(buf, n, "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\t"
                                 "Mask\t\tMTU\tWindow\tIRTT\n");
    if (eth_present() && netif.up) {
        /* addresses in network order, printed as the host's %08X of it */
        if (netif.gw && len < (long)n)
            len += ksnprintf(buf + len, n - (size_t)len,
                             "eth0\t00000000\t%08X\t0003\t0\t0\t0\t00000000\t0\t0\t0\n",
                             htonl(netif.gw));
        if (netif.ip && len < (long)n)
            len += ksnprintf(buf + len, n - (size_t)len,
                             "eth0\t%08X\t00000000\t0001\t0\t0\t0\t%08X\t0\t0\t0\n",
                             htonl(netif.ip & netif.mask), htonl(netif.mask));
    }
    return len < (long)n ? len : (long)n;
}

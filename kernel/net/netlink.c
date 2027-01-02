/* Rainyday: netlink (NETLINK_ROUTE), what ip(8) speaks. Requests are
   answered at once, into the socket's receive queue: the interfaces (lo
   and each Ethernet one), their IPv4 addresses and the routes, as dumps; and the
   changes a system makes at boot -- an address, the interface up or down,
   the default route -- for root. Also the older interface ioctls
   (ifconfig, route) and /proc/net/dev and /proc/net/route. */
#include <stdint.h>
#include "../ownabi.h"
#include "net.h"
#include "socket.h"
#include "nft.h"
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../errno.h"
#include "../uaccess.h"
#include "../ns.h"
#include "../uabi.h"
#include "../kprintf.h"
#include "../kmalloc.h"
#include "../lib/string.h"

/* the interfaces, addresses and routes are those of the network namespace at hand (the socket's) */
#define LO_UP   (*lo_up_of(net_now()))
#define LO_ADDR (*lo_addr_of(net_now()))
static struct netdev *nl_dev(int index)
{
    return netdev_by_index(index);
}

static struct netdev *nl_dev_name(const char *name)
{
    return netdev_by_name(name);
}

static int nl_used(int i)
{
    return netdev_here(&netdevs[i]);
}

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
#define RTM_NEWNEIGH 28
#define RTM_DELNEIGH 29
#define RTM_GETNEIGH 30
#define RTM_NEWRULE 32
#define RTM_DELRULE 33
#define RTM_GETRULE 34
#define RTM_GETQDISC 38
#define RTM_NEWNEXTHOP 104
#define RTM_DELNEXTHOP 105
#define RTM_GETNEXTHOP 106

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
#define IFA_CACHEINFO 6
#define IFA_FLAGS 8
#define IFA_RT_PRIORITY 9
#define IFA_PROTO 11
#define RTA_DST 1
#define RTA_OIF 4
#define RTA_GATEWAY 5
#define RTA_PREFSRC 7
#define RTA_TABLE 15
#define RTA_PRIORITY 6
#define RTA_METRICS 8
#define RTAX_MTU 2
#define RTAX_ADVMSS 8
#define RTAX_HOPLIMIT 10
#define RTA_EXPIRES 23
#define RTA_NH_ID 30
#define FRA_DST 1
#define FRA_SRC 2
#define FRA_IIFNAME 3
#define FRA_PRIORITY 6
#define FRA_FWMARK 10
#define FRA_SUPPRESS_PREFIXLEN 14
#define FRA_TABLE 15
#define FRA_FWMASK 16
#define FRA_OIFNAME 17
#define FRA_PAD 18
#define FRA_UID_RANGE 20
#define FRA_PROTOCOL 21
#define FRA_IP_PROTO 22
#define FRA_SPORT_RANGE 23
#define FRA_DPORT_RANGE 24
#define FRA_KNOWN 0x1F7C44Fu            /* bit n: FRA_n */

/* interface flags */
#define IFF_UP 0x1
#define IFF_BROADCAST 0x2
#define IFF_LOOPBACK 0x8
#define IFF_RUNNING 0x40
#define IFF_MULTICAST 0x1000
#define IFF_LOWER_UP 0x10000

#define ARPHRD_ETHER 1
#define ARPHRD_LOOPBACK 772
#define ARPHRD_NONE 65534
#define IFF_POINTOPOINT 0x10
#define IFF_NOARP 0x80
/* an Ethernet interface's flags, or an l3 one's (a TUN, as Linux's) */
#define DEV_IFF(d) ((d)->l3 ? IFF_POINTOPOINT | IFF_NOARP | IFF_MULTICAST : IFF_BROADCAST | IFF_MULTICAST | ((d)->noarp ? IFF_NOARP : 0))
#define LO_INDEX 1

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
    struct socket *s;                   /* (0: a notification, to groups) */
    uint32_t groups;
    uint8_t buf[4096];
    uint32_t len, msg;                  /* the message being built starts at msg */
    uint32_t seq, pid;
    /* a dump's filter (NETLINK_GET_STRICT_CHK): of messages of type, those
       with these (0: any) */
    struct { uint8_t on, proto, rtype; uint16_t type; uint32_t table; int index, master; char kind[16]; } only;
};

static void flush(struct out *o)
{
    if (o->len && o->s)
        nl_answer(o->s, o->buf, o->len);
    else if (o->len)
        nl_broadcast(NETLINK_ROUTE, o->groups, o->buf, o->len, 0, 0, 0, 0);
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

/* the kind an IFLA_LINKINFO's n bytes at p name, into k ("": none) */
static void link_kind(const uint8_t *p, uint32_t n, char k[16])
{
    memset(k, 0, 16);
    for (uint32_t at = 0; at + sizeof(struct rtattr) <= n;) {
        struct rtattr a;
        memcpy(&a, p + at, sizeof a);
        if (a.len < sizeof a || a.len > n - at)
            return;
        if (a.type == 1 && a.len - sizeof a < 16) {     /* IFLA_INFO_KIND */
            memcpy(k, p + at + sizeof a, a.len - sizeof a);
            return;
        }
        at += ALIGN4(a.len);
    }
}

/* the message just built is one the dump's filter wants */
static int wanted(const struct out *o)
{
    const uint8_t *m = o->buf + o->msg + sizeof(struct nlmsghdr);
    uint32_t at = o->msg + (uint32_t)sizeof(struct nlmsghdr);
    int index = 0, master = 0;
    uint32_t table = 0;
    uint16_t t_index = 0xFFFF, t_table = 0xFFFF, t_master = 0xFFFF;
    char kind[16] = "";
    switch (o->only.type) {
    case RTM_NEWLINK: memcpy(&index, m + 4, 4), at += 16, t_master = 10; break;         /* IFLA_MASTER */
    case RTM_NEWADDR: memcpy(&index, m + 4, 4), at += 8; break;
    case RTM_NEWNEIGH: memcpy(&index, m + 4, 4), at += 12, t_master = 9; break;         /* NDA_MASTER */
    case RTM_NEWROUTE:
        if ((o->only.proto && m[5] != o->only.proto) || (o->only.rtype && m[7] != o->only.rtype))
            return 0;
        table = m[4], at += 12, t_index = 4, t_table = 15;      /* RTA_OIF, RTA_TABLE */
        break;
    }
    while (at + sizeof(struct rtattr) <= o->len) {
        struct rtattr a;
        memcpy(&a, o->buf + at, sizeof a);
        if (a.len < sizeof a)
            break;
        if (o->only.kind[0] && (a.type & 0x3FFF) == 18 && at + a.len <= o->len)     /* IFLA_LINKINFO */
            link_kind(o->buf + at + sizeof a, a.len - (uint32_t)sizeof a, kind);
        if (a.len >= sizeof a + 4) {
            const uint8_t *v = o->buf + at + sizeof a;
            if (a.type == t_index)
                memcpy(&index, v, 4);
            if (a.type == t_table)
                memcpy(&table, v, 4);
            if (a.type == t_master)
                memcpy(&master, v, 4);
        }
        at += ALIGN4(a.len);
    }
    return (!o->only.index || index == o->only.index) && (!o->only.master || master == o->only.master) &&
           (!o->only.table || table == o->only.table) && (!o->only.kind[0] || !strcmp(kind, o->only.kind));
}

static void end(struct out *o)
{
    struct nlmsghdr *h = (struct nlmsghdr *)(o->buf + o->msg);
    if (o->only.on && h->type == o->only.type) {
        if (!wanted(o)) {
            o->len = o->msg;
            return;
        }
        h->flags |= 0x20;               /* NLM_F_DUMP_FILTERED */
    }
    ((struct nlmsghdr *)(o->buf + o->msg))->len = o->len - o->msg;
}

static void reply_error(struct out *o, const struct nlmsghdr *req, int err)
{
    /* NLM_F_CAPPED: only the request's header comes back */
    int32_t *e = begin(o, NLMSG_ERROR, 0x100, 4 + sizeof(struct nlmsghdr));
    e[0] = -errno_out(-err);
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

/* interface index: lo, or d */
static const char *qdisc_of(const struct netdev *d);

static void link_msg(struct out *o, int index, uint16_t flags)
{
    struct ifinfomsg *i = begin(o, RTM_NEWLINK, flags, sizeof *i);
    int lo = index == LO_INDEX;
    struct netdev *d = lo ? 0 : nl_dev(index);
    const char *name = lo ? "lo" : d->name;
    i->type = lo ? ARPHRD_LOOPBACK : d->l3 ? ARPHRD_NONE : ARPHRD_ETHER;
    i->index = index;
    i->flags = lo ? IFF_LOOPBACK | (LO_UP ? IFF_UP | IFF_RUNNING | IFF_LOWER_UP : 0)
                  : DEV_IFF(d) | (d->up ? IFF_UP : 0) |
                    (d->up && !d->nocarrier ? IFF_RUNNING | IFF_LOWER_UP : 0);
    i->change = 0xFFFFFFFFu;
    attr(o, IFLA_IFNAME, name, (uint32_t)strlen(name) + 1);
    attr32(o, IFLA_TXQLEN, lo ? 1000 : 1000);
    uint8_t operstate = lo ? (LO_UP ? 0 /* unknown */ : 2) : (uint8_t)netdev_operstate(d);
    attr(o, IFLA_OPERSTATE, &operstate, 1);
    uint8_t linkmode = 0;
    attr(o, IFLA_LINKMODE, &linkmode, 1);
    uint8_t carrier = lo ? 1 : d->up && !d->nocarrier;
    attr(o, 33 /* IFLA_CARRIER */, &carrier, 1);
    attr32(o, 27 /* IFLA_GROUP */, 0);
    attr32(o, 31 /* IFLA_NUM_TX_QUEUES */, 1);
    attr32(o, 32 /* IFLA_NUM_RX_QUEUES */, 1);
    attr32(o, IFLA_MTU, lo ? 65536 : (uint32_t)NETDEV_MTU(d));
    attr(o, IFLA_QDISC, qdisc_of(d), (uint32_t)strlen(qdisc_of(d)) + 1);
    uint8_t mac[6] = { 0 }, bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    if (lo || !d->l3) {                 /* (a TUN has no link-layer address) */
        attr(o, IFLA_ADDRESS, lo ? mac : d->mac, 6);
        attr(o, IFLA_BROADCAST, lo ? mac : bcast, 6);
    }
    uint64_t st[24];
    memset(st, 0, sizeof st);
    if (!lo) {
        st[0] = d->rx_packets;
        st[1] = d->tx_packets;
        st[2] = d->rx_bytes;
        st[3] = d->tx_bytes;
        st[6] = d->rx_dropped;
        st[7] = d->tx_dropped;
    } else {
        st[0] = st[1] = net_nif()->lo_packets;
        st[2] = st[3] = net_nif()->lo_bytes;
    }
    attr(o, IFLA_STATS64, st, sizeof st);
    uint32_t st32[24];
    for (int k = 0; k < 24; k++)
        st32[k] = (uint32_t)st[k];
    attr(o, IFLA_STATS, st32, sizeof st32);
    if (d && d->master)
        attr32(o, 10 /* IFLA_MASTER */, (uint32_t)d->master);
    if (d && d->veth)
        attr32(o, 5 /* IFLA_LINK */, (uint32_t)((struct netdev *)d->priv)->index);
    if (d && d->vlan_proto)
        attr32(o, 5 /* IFLA_LINK */, (uint32_t)d->lower);
    if (d && (d->bridge || d->veth || d->master || d->dummy || d->vlan_proto || tun_is(d))) {   /* IFLA_LINKINFO: IFLA_INFO_KIND, or a port's IFLA_INFO_SLAVE_KIND */
        struct rtattr *li = (struct rtattr *)(o->buf + o->len);
        li->type = 18;                  /* (without NLA_F_NESTED, as Linux: ip tuntap show skips it with that) */
        o->len += sizeof *li;
        if (d->veth)
            attr(o, 1, "veth", 5);
        if (tun_is(d))
            attr(o, 1, "tun", 4);
        if (d->dummy)
            attr(o, 1, "dummy", 6);
        if (d->vlan_proto) {
            attr(o, 1, "vlan", 5);
            struct rtattr *data = (struct rtattr *)(o->buf + o->len);
            data->type = 2;             /* IFLA_INFO_DATA */
            o->len += sizeof *data;
            uint16_t proto = htons((uint16_t)d->vlan_proto), id = (uint16_t)d->vlan;
            uint32_t fl[2] = { 1 /* VLAN_FLAG_REORDER_HDR */, 0xFFFFFFFFu };
            attr(o, 5, &proto, 2);      /* IFLA_VLAN_PROTOCOL */
            attr(o, 1, &id, 2);
            attr(o, 2, fl, 8);
            data->len = (uint16_t)((o->buf + o->len) - (uint8_t *)data);
        }
        if (d->bridge || d->master)
            attr(o, d->bridge ? 1 : 4, "bridge", 7);
        li->len = (uint16_t)((o->buf + o->len) - (uint8_t *)li);
    }
    end(o);
}

/* ticks from now to t, in seconds; 0: forever */
static uint32_t life_left(uint64_t t)
{
    return !t ? 0xFFFFFFFFu : t > ticks ? (uint32_t)((t - ticks) / HZ) : 0;
}

/* lo's 127.0.0.1/8, a flag and not on a list */
static const struct ip4a lo_a4 = { .ip = IP4(127, 0, 0, 1), .peer = IP4(127, 0, 0, 1), .mask = IP4(255, 0, 0, 0), .scope = 254 };

static void addr_msg(struct out *o, int index, const struct ip4a *a4, uint16_t flags)
{
    struct netdev *d = index == LO_INDEX ? 0 : nl_dev(index);
    const char *name = a4->label[0] ? a4->label : d ? d->name : "lo";
    struct ifaddrmsg *a = begin(o, RTM_NEWADDR, flags, sizeof *a);
    a->family = AF_INET;
    a->prefixlen = (uint8_t)ip4_plen(a4->mask);
    uint32_t fl = (a4->valid ? 0 : 0x80) | (a4->secondary ? 0x01 : 0) | (a4->noprefix ? 0x200 : 0) |
                  (a4->pref && a4->pref <= ticks ? 0x20 : 0);   /* IFA_F_PERMANENT, SECONDARY, NOPREFIXROUTE, DEPRECATED */
    a->flags = (uint8_t)fl;
    a->scope = a4->scope;
    a->index = (uint32_t)index;
    attr_ip(o, IFA_ADDRESS, a4->peer);
    attr_ip(o, IFA_LOCAL, a4->ip);
    if (a4->bcast)
        attr_ip(o, IFA_BROADCAST, a4->bcast);
    attr(o, IFA_LABEL, name, (uint32_t)strlen(name) + 1);
    if (a4->proto)
        attr(o, IFA_PROTO, &a4->proto, 1);
    attr32(o, IFA_FLAGS, fl);           /* as Linux, always (resolved needs it) */
    if (a4->metric)
        attr32(o, IFA_RT_PRIORITY, a4->metric);
    uint32_t ci[4] = { life_left(a4->pref), life_left(a4->valid), 0, 0 };
    attr(o, IFA_CACHEINFO, ci, sizeof ci);
    end(o);
}

static void route_msg(struct out *o, struct netdev *d, uint32_t dst, int dst_len, uint32_t gw, const struct ip4a *a, uint16_t flags)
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
        attr_ip(o, RTA_PREFSRC, a->ip);
    if (!gw && a->metric)
        attr32(o, RTA_PRIORITY, a->metric);
    attr32(o, RTA_OIF, (uint32_t)d->index);
    end(o);
}

static void metrics_attr(struct out *o, int mtu, int advmss, int hops)
{
    if (!mtu && !advmss && !hops)
        return;
    struct rtattr *m = (struct rtattr *)(o->buf + o->len);
    m->type = RTA_METRICS;
    o->len += sizeof *m;
    if (mtu)
        attr32(o, RTAX_MTU, (uint32_t)mtu);
    if (advmss)
        attr32(o, RTAX_ADVMSS, (uint32_t)advmss);
    if (hops)
        attr32(o, RTAX_HOPLIMIT, (uint32_t)hops);
    m->len = (uint16_t)((o->buf + o->len) - (uint8_t *)m);
}

/* a route of the tables (net/fib.c) */
static void fib_route_msg(struct out *o, const struct fib_route *f, uint16_t flags)
{
    struct rtmsg *r = begin(o, RTM_NEWROUTE, flags, sizeof *r);
    r->family = AF_INET;
    r->dst_len = f->plen;
    r->table = f->table < 256 ? (uint8_t)f->table : 252;    /* (RT_TABLE_COMPAT: the attribute says) */
    r->protocol = f->protocol ? f->protocol : 4;
    r->scope = f->scope;
    r->type = f->type;
    attr32(o, RTA_TABLE, f->table);
    if (f->plen)
        attr_ip(o, RTA_DST, f->dst);
    if (f->gw)
        attr_ip(o, RTA_GATEWAY, f->gw);
    if (f->prefsrc)
        attr_ip(o, RTA_PREFSRC, f->prefsrc);
    if (f->metric)
        attr32(o, RTA_PRIORITY, f->metric);
    if (f->oif)
        attr32(o, RTA_OIF, (uint32_t)f->oif);
    if (f->nh_id)
        attr32(o, RTA_NH_ID, f->nh_id);
    metrics_attr(o, f->mtu, f->advmss, f->hops);
    end(o);
}

/* ---- IPv6 (ipv6.c): addresses, routes, neighbours ---- */
#define AF_INET6_ 10

static void addr6_msg(struct out *o, const struct ip6_addr_info *x, int lo, uint16_t flags)
{
    struct ifaddrmsg *a = begin(o, RTM_NEWADDR, flags, sizeof *a);
    a->family = AF_INET6_;
    a->prefixlen = lo ? 128 : x->plen;
    a->flags = lo ? 0x80 : x->flags;
    a->scope = lo ? 254 : x->scope;
    a->index = lo ? (uint32_t)LO_INDEX : (uint32_t)x->index;
    attr(o, IFA_ADDRESS, lo ? in6_loopback : x->a, 16);
    attr32(o, 8, lo ? 0x80 : x->flags);         /* IFA_FLAGS */
    uint32_t ci[4] = { lo ? 0xFFFFFFFFu : x->pref, lo ? 0xFFFFFFFFu : x->valid, 0, 0 };   /* IFA_CACHEINFO */
    attr(o, 6, ci, sizeof ci);
    end(o);
}

static void route6_msg(struct out *o, const struct ip6_route_info *f, uint16_t flags)
{
    struct rtmsg *r = begin(o, RTM_NEWROUTE, flags, sizeof *r);
    r->family = AF_INET6_;
    r->dst_len = f->plen;
    r->table = f->table < 256 ? (uint8_t)f->table : 252;
    r->protocol = f->protocol ? f->protocol : 4;
    r->scope = 0;                       /* (IPv6 routes: universe, as Linux's) */
    r->type = f->type;
    attr32(o, RTA_TABLE, f->table);
    if (f->plen)
        attr(o, RTA_DST, f->dst, 16);
    if (!in6_is_any(f->gw))
        attr(o, RTA_GATEWAY, f->gw, 16);
    attr32(o, RTA_PRIORITY, f->metric);
    if (f->index)
        attr32(o, RTA_OIF, (uint32_t)f->index);
    if (!in6_is_any(f->src))
        attr(o, RTA_PREFSRC, f->src, 16);
    if (f->nh_id)
        attr32(o, RTA_NH_ID, f->nh_id);
    metrics_attr(o, f->mtu, f->advmss, f->hops);
    uint32_t ci[8] = { [2] = f->expires * 100 };        /* RTA_CACHEINFO's rta_expires, in USER_HZ */
    if (f->expires)
        attr(o, 12, ci, sizeof ci);
    end(o);
}

static void dump6(struct out *o, uint16_t type)
{
    struct ip6_addr_info x;
    if (type == RTM_GETADDR) {
        if (loopback_ok())
            addr6_msg(o, 0, 1, NLM_F_MULTI);     /* (::1: x is not read) */
        for (int i = 0, r; (r = ip6_addr_at(i, &x)) >= 0; i++)
            if (r && nl_dev(x.index))
                addr6_msg(o, &x, 0, NLM_F_MULTI);
    } else if (type == RTM_GETROUTE) {
        struct ip6_route_info f;
        if (loopback_ok()) {            /* ::1 dev lo proto kernel metric 256 */
            memset(&f, 0, sizeof f);
            f.plen = 128, f.type = RTN_UNICAST, f.protocol = 2, f.index = LO_INDEX, f.metric = 256, f.table = 254;
            memcpy(f.dst, in6_loopback, 16);
            route6_msg(o, &f, NLM_F_MULTI);
        }
        for (int i = 0, r; (r = ip6_addr_at(i, &x)) >= 0; i++) {    /* each address's prefix: on link */
            struct netdev *d = r ? nl_dev(x.index) : 0;
            if (!d || !d->up || x.plen == 128)
                continue;
            memset(&f, 0, sizeof f);
            f.plen = x.plen, f.type = RTN_UNICAST, f.protocol = 2, f.index = x.index, f.metric = 256, f.table = 254;
            for (int b = 0; b < x.plen; b++)
                if (x.a[b / 8] & (0x80 >> (b % 8)))
                    f.dst[b / 8] |= (uint8_t)(0x80 >> (b % 8));
            route6_msg(o, &f, NLM_F_MULTI);
        }
        for (int i = 0, r; (r = ip6_route_at(i, &f)) >= 0; i++)
            if (r)
                route6_msg(o, &f, NLM_F_MULTI);
    } else if (type == RTM_GETNEIGH) {
        int index, state;
        uint8_t a[16], mac[6];
        for (int i = 0, r; (r = ip6_neigh_at(i, &index, a, mac, &state)) >= 0; i++) {
            if (!r || !nl_dev(index))
                continue;
            uint8_t *m = begin(o, RTM_NEWNEIGH, NLM_F_MULTI, 12);
            m[0] = AF_INET6_;
            memcpy(m + 4, &index, 4);
            uint16_t st = state == 3 ? 0x80 : state == 2 ? 0x02 : 0x01;         /* NUD_REACHABLE, NUD_INCOMPLETE */
            memcpy(m + 8, &st, 2);
            m[11] = 1;
            attr(o, 1, a, 16);
            if (state == 2)
                attr(o, 2, mac, 6);
            end(o);
        }
    }
}

static void fib_rule_msg(struct out *o, const struct fib_rule *u, uint16_t flags, int six)
{
    uint8_t *f = begin(o, RTM_NEWRULE, flags, 12);   /* struct fib_rule_hdr */
    f[0] = six ? AF_INET6_ : AF_INET;
    f[4] = u->table < 256 ? (uint8_t)u->table : 252;
    f[7] = u->action;
    f[1] = u->dst_len, f[2] = u->src_len, f[3] = u->tos;
    uint32_t fl = (u->invert ? 2u : 0) |        /* FIB_RULE_INVERT, _IIF_DETACHED, _OIF_DETACHED: no such interface now */
                  (u->iif[0] && strcmp(u->iif, "lo") != 0 && !nl_dev_name(u->iif) ? 8u : 0) |
                  (u->oif[0] && strcmp(u->oif, "lo") != 0 && !nl_dev_name(u->oif) ? 16u : 0);
    memcpy(f + 8, &fl, 4);              /* (in the CPU's byte order) */
    if (u->dst_len)
        attr(o, FRA_DST, u->dst, six ? 16 : 4);
    if (u->src_len)
        attr(o, FRA_SRC, u->src, six ? 16 : 4);
    if (u->iif[0])
        attr(o, FRA_IIFNAME, u->iif, (uint32_t)strlen(u->iif) + 1);
    if (u->oif[0])
        attr(o, FRA_OIFNAME, u->oif, (uint32_t)strlen(u->oif) + 1);
    if (u->has_uid)
        attr(o, FRA_UID_RANGE, u->uid, 8);
    if (u->proto)
        attr(o, FRA_IP_PROTO, &u->proto, 1);
    if (u->sport[0])
        attr(o, FRA_SPORT_RANGE, u->sport, 4);
    if (u->dport[0])
        attr(o, FRA_DPORT_RANGE, u->dport, 4);
    attr32(o, FRA_PRIORITY, u->prio);
    if (u->action == FR_TO_TBL)
        attr32(o, FRA_TABLE, u->table);
    if (u->fwmask) {
        attr32(o, FRA_FWMARK, u->fwmark);
        attr32(o, FRA_FWMASK, u->fwmask);
    }
    if (u->suppress_plen >= 0)
        attr32(o, FRA_SUPPRESS_PREFIXLEN, (uint32_t)u->suppress_plen);
    attr(o, FRA_PROTOCOL, &u->protocol, 1);
    end(o);
}

static void dump(struct out *o, uint16_t type, uint8_t family)
{
    if (family == AF_INET6_ && type != RTM_GETLINK && type != RTM_GETRULE) {
        dump6(o, type);
        done(o);
        return;
    }
    int also6 = family == 0 && (type == RTM_GETADDR || type == RTM_GETROUTE || type == RTM_GETNEIGH);
    switch (type) {
    case RTM_GETLINK:
        link_msg(o, LO_INDEX, NLM_F_MULTI);
        for (int i = 0; i < NETDEV_MAX; i++)
            if (nl_used(i))
                link_msg(o, netdevs[i].index, NLM_F_MULTI);
        break;
    case RTM_GETADDR:
        if (family && family != AF_INET)
            break;
        if (LO_ADDR)
            addr_msg(o, LO_INDEX, &lo_a4, NLM_F_MULTI);
        for (const struct ip4a *a = net_nif()->lo4; a; a = a->next)
            addr_msg(o, LO_INDEX, a, NLM_F_MULTI);
        for (int i = 0; i < NETDEV_MAX; i++)
            for (const struct ip4a *a = nl_used(i) ? netdevs[i].a4 : 0; a; a = a->next)
                addr_msg(o, netdevs[i].index, a, NLM_F_MULTI);
        break;
    case RTM_GETROUTE: {
        if (family && family != AF_INET)
            break;
        struct netdev *g = nl_dev(net_nif()->gw_index);
        if (g && g->up && net_nif()->gw)
            route_msg(o, g, 0, 0, net_nif()->gw, 0, NLM_F_MULTI);
        for (int i = 0; i < NETDEV_MAX; i++) {
            struct netdev *d = &netdevs[i];
            if (!nl_used(i))
                continue;
            for (const struct ip4a *a = d->up ? d->a4 : 0; a; a = a->next)
                if (ip4_routed(a))
                    route_msg(o, d, a->peer & a->mask, ip4_plen(a->mask), 0, a, NLM_F_MULTI);
        }
        for (int i = 0; i < 256; i++)
            if (fib_route_at(i))
                fib_route_msg(o, fib_route_at(i), NLM_F_MULTI);
        break;
    }
    case RTM_GETRULE:
        if (family && family != AF_INET && family != AF_INET6_)
            break;
        for (int six = 0; six < 2; six++)
            for (int i = 0; i < 64; i++)
                if (fib_rule_at(i, six) && (!family || family == (six ? AF_INET6_ : AF_INET)))
                    fib_rule_msg(o, fib_rule_at(i, six), NLM_F_MULTI, six);
        break;
    case RTM_GETNEIGH: {                /* the ARP cache */
        if (family && family != AF_INET)
            break;
        int index, known;
        uint32_t ip;
        uint8_t mac[6];
        for (int i = 0, r; (r = arp_entry(i, &index, &ip, mac, &known)) >= 0; i++) {
            if (!r || !nl_dev(index))
                continue;
            uint8_t *m = begin(o, RTM_NEWNEIGH, NLM_F_MULTI, 12);   /* struct ndmsg */
            m[0] = AF_INET;
            memcpy(m + 4, &index, 4);
            uint16_t state = known == 3 ? 0x80 : 0x02;      /* NUD_PERMANENT, NUD_REACHABLE */
            memcpy(m + 8, &state, 2);
            m[11] = 1;                  /* RTN_UNICAST */
            attr_ip(o, 1, ip);          /* NDA_DST */
            attr(o, 2, mac, 6);         /* NDA_LLADDR */
            end(o);
        }
        break;
    }
    }
    if (also6)
        dump6(o, type);
    done(o);
}

/* the attribute type in a request's attributes, or 0 */
/* the payload of the first attribute of that type, if it has need bytes at
   least (a shorter one is not there: its readers read need bytes; a
   zero-length one had them read past it, the second audit's low list) */
static const void *find_attr(const struct nlmsghdr *h, uint32_t body, uint16_t type, uint32_t need)
{
    uint32_t off = (uint32_t)sizeof *h + ALIGN4(body);
    while (off + sizeof(struct rtattr) <= h->len) {
        const struct rtattr *a = (const struct rtattr *)((const uint8_t *)h + off);
        if (a->len < sizeof *a || off + a->len > h->len)
            break;
        if ((a->type & 0x3fff) == type)     /* (NLA_F_NESTED, NLA_F_NET_BYTEORDER: flags) */
            return a->len >= sizeof *a + need ? a + 1 : 0;
        off += ALIGN4(a->len);
    }
    return 0;
}

/* IFLA_IFNAME, into out as a string: 1, 0 (none) or -EINVAL (empty,
   longer than 16 bytes, or 16 without a NUL). A lookup used it where it
   lay, unterminated (the audit's low list). */
static int ifname_attr(const struct nlmsghdr *h, uint32_t body, char out[16])
{
    const char *name = find_attr(h, body, IFLA_IFNAME, 0);
    if (!name)
        return 0;
    const struct rtattr *a = (const struct rtattr *)name - 1;
    uint32_t len = a->len - (uint32_t)sizeof *a;
    if (len == 0 || len > 16)
        return -EINVAL;
    uint32_t k = 0;
    while (k < len && name[k])
        k++;
    if (k > 15)
        return -EINVAL;
    memcpy(out, name, k);
    out[k] = 0;
    return 1;
}

/* the interface a link message names (IFLA_IFNAME), or 0 */
static int name_index(const struct nlmsghdr *h)
{
    char want[16];
    struct netdev *d = ifname_attr(h, sizeof(struct ifinfomsg), want) > 0 ? nl_dev_name(want) : 0;
    return d ? d->index : 0;
}

/* IFLA_LINKINFO's IFLA_INFO_KIND is kind */
static int link_kind_is(const struct nlmsghdr *h, uint32_t body, const char *kind)
{
    const struct rtattr *li = find_attr(h, body, 18 /* IFLA_LINKINFO */, 0);
    if (!li)
        return 0;
    li--;
    uint32_t off = sizeof *li, n = strlen(kind);
    while (off + sizeof(struct rtattr) <= li->len) {
        const struct rtattr *a = (const struct rtattr *)((const uint8_t *)li + off);
        if (a->len < sizeof *a || off + a->len > li->len)
            break;
        if ((a->type & 0x3fff) == 1 /* IFLA_INFO_KIND */) {
            uint32_t l = a->len - (uint32_t)sizeof *a;
            const char *s = (const char *)(a + 1);
            return (l == n || (l == n + 1 && s[n] == 0)) && memcmp(s, kind, n) == 0;
        }
        off += ALIGN4(a->len);
    }
    return 0;
}

/* a new link-layer address (ip link set X address A, SIOCSIFHWADDR):
   a unicast one, not all zeros (else EADDRNOTAVAIL, as Linux), on an
   Ethernet interface whose driver can take it */
/* a device's MTU: 68 (IPv4's least) to ETH_MTU (nothing here sends more,
   or fragments); lo's stays 65536. TCP's MSS and what IP sends out of it
   follow it */
static int set_mtu(int index, int mtu)
{
    if (index == LO_INDEX)
        return mtu == 65536 ? 0 : -EINVAL;
    struct netdev *d = nl_dev(index);
    if (!d)
        return -ENODEV;
    if (mtu < 68 || mtu > ETH_MTU)
        return -EINVAL;
    if (d->vlan_proto && netdev_any(d->lower) && mtu > NETDEV_MTU(netdev_any(d->lower)))
        return -ERANGE;                 /* (as Linux: not more than the interface below) */
    d->mtu = mtu;
    return 0;
}

static int set_mac(int index, const uint8_t *mac)
{
    struct netdev *d = nl_dev(index);
    if (!d)
        return index == LO_INDEX ? -EOPNOTSUPP : -ENODEV;
    if (d->l3 || !d->set_mac)
        return -EOPNOTSUPP;
    if ((mac[0] & 1) || !(mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]))
        return -EADDRNOTAVAIL;
    int err = d->set_mac(d, mac);
    if (err)
        return err;
    int same = memcmp(d->mac, mac, 6) == 0;
    uint8_t was[6];
    memcpy(was, d->mac, 6);
    memcpy(d->mac, mac, 6);
    vlan_mac(d, was);
    if (!same)
        net_arp_notify(d);
    return 0;
}

/* a VLAN whose interface below is down: it cannot go up */
static int lower_down(const struct netdev *d)
{
    struct netdev *l = d->vlan_proto ? netdev_any(d->lower) : 0;
    return l && !l->up;
}

/* a rename (ip link set X name Y, SIOCSIFNAME): only while down, as
   Linux; its /sys entries follow it */
static int rename_dev(int index, const char *want)
{
    struct netdev *d = nl_dev(index);
    if (!d)
        return index == LO_INDEX ? (LO_UP ? -EBUSY : -EOPNOTSUPP) : -ENODEV;
    char name[16];
    int err = netdev_name(want, name);
    if (err)
        return err;
    if (strcmp(name, d->name) == 0)
        return 0;
    if (strcmp(name, "lo") == 0 || nl_dev_name(name))
        return -EEXIST;
    if (d->up)
        return -EBUSY;
    char old[16];
    memcpy(old, d->name, sizeof old);
    sysfs_net_rename(d, old, name);
    ip4_renamed(d);
    nl_link_notice(d, 0);               /* (as Linux: an RTM_NEWLINK with the new name; by SIOCSIFNAME,
                                           rumpnic's, none came: networkd kept "tun0", unmanaged) */
    return 0;
}

/* the default route: through gw, on interface index (0: the one whose
   subnet gw is on) */
static int set_gateway(uint32_t gw, int index)
{
    struct netdev *d = index ? nl_dev(index) : 0;
    for (int i = 0; !d && i < NETDEV_MAX; i++)
        if (nl_used(i) && ip4_subnet(&netdevs[i], gw))
            d = &netdevs[i];
    if (!d)
        return -ENETUNREACH;
    net_nif()->gw = gw;
    net_nif()->gw_index = d->index;
    return 0;
}

/* ---- notifications: what changed, to the listeners of its group (as
   Linux's rtnetlink: networkd waits for its address and routes to be
   told before it calls a link configured) ---- */
#define GRP_LINK  0x01                  /* RTNLGRP_LINK */
#define GRP_IFADDR 0x10                 /* RTNLGRP_IPV4_IFADDR */
#define GRP_ROUTE 0x40                  /* RTNLGRP_IPV4_ROUTE */

#define GRP_IFADDR6 0x100               /* RTNLGRP_IPV6_IFADDR */
#define GRP_ROUTE6 0x400                /* RTNLGRP_IPV6_ROUTE */
#define GRP_NEXTHOP 0x80000000u         /* RTNLGRP_NEXTHOP */

static struct out *notice(uint32_t groups)
{
    struct out *o = kmalloc(sizeof *o);
    if (o) {
        o->only.on = 0;
        o->s = 0;
        o->groups = groups;
        o->len = o->msg = o->seq = o->pid = 0;
    }
    return o;
}

static void notice_send(struct out *o, uint16_t type)
{
    if (!o)
        return;
    if (o->len)
        ((struct nlmsghdr *)(o->buf + o->msg))->type = type;
    flush(o);
    kfree(o);
}

void nl_addr4_notice(int index, const struct ip4a *a, int gone)
{
    struct out *n = notice(GRP_IFADDR);
    if (n)
        addr_msg(n, index, a, 0);
    notice_send(n, gone ? RTM_DELADDR : RTM_NEWADDR);
}

void nl_addr6_notice(const struct ip6_addr_info *x, int gone)
{
    struct out *n = notice(GRP_IFADDR6);
    if (n)
        addr6_msg(n, x, 0, 0);
    notice_send(n, gone ? RTM_DELADDR : RTM_NEWADDR);
}

void nl_route6_notice(const struct ip6_route_info *r, int gone)
{
    struct out *n = notice(GRP_ROUTE6);
    if (n)
        route6_msg(n, r, 0);
    notice_send(n, gone ? RTM_DELROUTE : RTM_NEWROUTE);
}

/* ---- nexthop objects (net/nexthop.c) ---- */
#define NHA_ID 1
#define NHA_BLACKHOLE 4
#define NHA_OIF 5
#define NHA_GATEWAY 6

static int nh_has_gw(const struct nexthop *n)
{
    return !in6_is_any(n->gw);
}

static void nh_msg(struct out *o, const struct nexthop *n, uint16_t flags)
{
    uint8_t *m = begin(o, RTM_NEWNEXTHOP, flags, 8);    /* struct nhmsg */
    uint32_t fl = n->onlink ? 4 : 0;    /* RTNH_F_ONLINK */
    m[0] = n->family;
    m[1] = n->family == AF_INET && !n->blackhole ? nh_has_gw(n) ? 253 : 254 : 0;     /* its scope: link, host */
    m[2] = n->protocol;
    memcpy(m + 4, &fl, 4);
    attr32(o, NHA_ID, n->id);
    if (n->blackhole)
        attr(o, NHA_BLACKHOLE, "", 0);
    if (n->oif)
        attr32(o, NHA_OIF, (uint32_t)n->oif);
    if (nh_has_gw(n))
        attr(o, NHA_GATEWAY, n->gw, n->family == AF_INET ? 4 : 16);
    end(o);
}

void nl_nexthop_notice(const struct nexthop *n, int gone)
{
    struct out *o = notice(GRP_NEXTHOP);
    if (o)
        nh_msg(o, n, 0);
    notice_send(o, gone ? RTM_DELNEXTHOP : RTM_NEWNEXTHOP);
}

/* RTM_NEWNEXTHOP */
static int nh_new(const struct nlmsghdr *h)
{
    const uint8_t *m = (const uint8_t *)(h + 1);
    uint32_t fl;
    memcpy(&fl, m + 4, 4);
    if (m[1] || m[3] || (fl & ~4u))
        return -EINVAL;
    for (uint32_t at = (uint32_t)sizeof *h + 8; at + sizeof(struct rtattr) <= h->len;) {
        const struct rtattr *x = (const struct rtattr *)((const uint8_t *)h + at);
        int t = x->type & 0x3fff;
        if (x->len < sizeof *x || at + x->len > h->len)
            return -EINVAL;
        if (t != NHA_ID && t != NHA_BLACKHOLE && t != NHA_OIF && t != NHA_GATEWAY)
            return -EOPNOTSUPP;         /* (a group, a tunnel, a bridge's fdb) */
        at += ALIGN4(x->len);
    }
    const uint32_t *id = find_attr(h, 8, NHA_ID, 4), *oif = find_attr(h, 8, NHA_OIF, 4);
    int six = m[0] == AF_INET6_;
    if (!six && m[0] != AF_INET)
        return -EINVAL;
    const uint8_t *gw = find_attr(h, 8, NHA_GATEWAY, six ? 16 : 4);
    struct nexthop n;
    memset(&n, 0, sizeof n);
    n.id = id ? *id : 0;
    n.family = m[0];
    n.protocol = m[2];
    n.onlink = (fl & 4) != 0;
    n.blackhole = find_attr(h, 8, NHA_BLACKHOLE, 0) != 0;
    if (n.blackhole) {
        if (oif || gw)
            return -EINVAL;
    } else {
        struct netdev *d = oif ? nl_dev((int)*oif) : 0;
        if (!d)
            return -EINVAL;             /* (Linux's, for an interface not there too) */
        if (!d->up)
            return -ENETDOWN;
        n.oif = d->index;
        if (gw)
            memcpy(n.gw, gw, six ? 16 : 4);
        if (!six && nh_has_gw(&n) && !n.onlink) {      /* reached on that interface, not by another gateway */
            uint32_t ip, hop;
            memcpy(&ip, gw, 4);
            ip = ntohl(ip);
            if (net_is_ours(ip) || (!ip4_subnet(d, ip) && (net_route(ip, &hop) != d || hop != ip)))
                return -ENETUNREACH;
        }
    }
    int e = nh_set(&n, (h->flags & 0x400) != 0, (h->flags & 0x200) != 0, (h->flags & 0x100) != 0);
    if (!e)
        nl_nexthop_notice(&n, 0);
    return e;
}

/* RTM_GETNEXTHOP: one, or all (of an interface) */
static int nh_get(struct out *o, const struct nlmsghdr *h)
{
    if (h->flags & NLM_F_DUMP) {
        const uint32_t *oif = h->len >= sizeof *h + 8 ? find_attr(h, 8, NHA_OIF, 4) : 0;
        int groups = h->len >= sizeof *h + 8 && find_attr(h, 8, 9 /* NHA_GROUPS */, 0) != 0;
        for (struct nexthop *n = nh_after(0); n && !groups; n = nh_after(n->id))
            if (!oif || n->oif == (int)*oif)
                nh_msg(o, n, NLM_F_MULTI);
        done(o);
        return 0;
    }
    if (h->len < sizeof *h + 8)
        return -EINVAL;
    const uint32_t *id = find_attr(h, 8, NHA_ID, 4);
    if (!id || !*id)
        return -EINVAL;
    struct nexthop *n = nh_find(*id);
    if (!n)
        return -ENOENT;
    nh_msg(o, n, 0);
    return 0;
}

/* a route asked for, told back as it was asked (the kernel keeps only the
   gateway and each address's subnet; what it was asked is what was set) */
static void notice_route(const struct nlmsghdr *h, uint16_t type)
{
    struct out *o = notice(((const struct rtmsg *)(h + 1))->family == AF_INET6_ ? GRP_ROUTE6 : GRP_ROUTE);
    if (!o || h->len > sizeof o->buf - 64) {
        kfree(o);
        return;
    }
    uint32_t body = h->len - (uint32_t)sizeof *h;
    void *b = begin(o, type, 0, 0);
    memcpy(b, h + 1, body);
    o->len += ALIGN4(body);
    end(o);
    flush(o);
    kfree(o);
}

/* ---- tc: root qdiscs that shape nothing, and u32 filters whose actions
   are checksum fixes (libvirt's network: an htb root on its bridge, with
   a filter fixing DHCP replies' UDP checksums; ours are always whole, so
   csum changes nothing). A class (a rate, to be enforced), another
   qdisc, a filter that classifies or does anything else: EOPNOTSUPP. */
struct tcmsg_k {
    uint8_t family, pad1;
    uint16_t pad2;
    int32_t ifindex;
    uint32_t handle, parent, info;
};
#define TC_H_ROOT 0xFFFFFFFFu

static const char *qdisc_of(const struct netdev *d)
{
    return !d ? "noqueue" : d->qdisc[0] ? d->qdisc : d->bridge || d->l3 || d->dummy || d->vlan_proto ? "noqueue" : "pfifo_fast";
}

/* the attributes nested in a (an rtattr's payload): the first of type, or 0 */
static const struct rtattr *nested_attr(const struct rtattr *a, uint16_t type)
{
    uint32_t off = sizeof *a;
    while (off + sizeof *a <= a->len) {
        const struct rtattr *x = (const struct rtattr *)((const uint8_t *)a + off);
        if (x->len < sizeof *x || off + x->len > a->len)
            return 0;
        if ((x->type & 0x3fff) == type)
            return x;
        off += ALIGN4(x->len);
    }
    return 0;
}

static int str_attr_is(const struct rtattr *a, const char *s)
{
    uint32_t l = a ? a->len - (uint32_t)sizeof *a : 0, n = strlen(s);
    return a && (l == n || (l == n + 1 && ((const char *)(a + 1))[n] == 0)) && memcmp(a + 1, s, n) == 0;
}

/* every attribute nested in a passes ok (0: refused) */
static int nested_all(const struct rtattr *a, int (*ok)(const struct rtattr *))
{
    uint32_t off = sizeof *a;
    while (off + sizeof *a <= a->len) {
        const struct rtattr *x = (const struct rtattr *)((const uint8_t *)a + off);
        if (x->len < sizeof *x || off + x->len > a->len || !ok(x))
            return 0;
        off += ALIGN4(x->len);
    }
    return 1;
}

static int csum_action(const struct rtattr *x)     /* one of TCA_U32_ACT's: TCA_ACT_KIND "csum" */
{
    return str_attr_is(nested_attr(x, 1), "csum");
}

static int u32_opt_ok(const struct rtattr *x)      /* TCA_U32_SEL, TCA_U32_ACT (csum alone), TCA_U32_FLAGS */
{
    int t = x->type & 0x3fff;
    return t == 5 || t == 11 || (t == 7 && nested_all(x, csum_action));
}

static int tc_change(const struct nlmsghdr *h)
{
    if (h->len < sizeof *h + sizeof(struct tcmsg_k))
        return -EINVAL;
    const struct tcmsg_k *t = (const void *)(h + 1);
    struct netdev *d = nl_dev(t->ifindex);
    if (!d)
        return t->ifindex == LO_INDEX ? -EOPNOTSUPP : -ENODEV;
    const struct rtattr *kind = find_attr(h, sizeof *t, 1 /* TCA_KIND */, 0);
    if (kind)
        kind--;
    const struct rtattr *opt = find_attr(h, sizeof *t, 2 /* TCA_OPTIONS */, 0);
    if (opt)
        opt--;
    switch (h->type) {
    case 36:                            /* RTM_NEWQDISC */
        if (t->parent != TC_H_ROOT)
            return -EOPNOTSUPP;         /* (ingress, a class's child) */
        if (!str_attr_is(kind, "htb") && !str_attr_is(kind, "noqueue") &&
            !str_attr_is(kind, "pfifo_fast") && !str_attr_is(kind, "fq_codel"))
            return -EOPNOTSUPP;
        if (d->qdisc[0] && (h->flags & 0x200 /* NLM_F_EXCL */))
            return -EEXIST;
        memset(d->qdisc, 0, sizeof d->qdisc);
        memcpy(d->qdisc, kind + 1, kind->len - sizeof *kind < sizeof d->qdisc - 1 ?
                                   kind->len - sizeof *kind : sizeof d->qdisc - 1);
        d->qhandle = t->handle;
        d->tfilters = 0;
        return 0;
    case 37:                            /* RTM_DELQDISC */
        if (t->parent != TC_H_ROOT)
            return -EOPNOTSUPP;
        if (!d->qdisc[0])
            return -ENOENT;
        d->qdisc[0] = 0;
        d->qhandle = 0;
        d->tfilters = 0;
        return 0;
    case 40:                            /* RTM_NEWTCLASS: a rate would have to be kept to */
        return -EOPNOTSUPP;
    case 44:                            /* RTM_NEWTFILTER */
        if (strcmp(d->qdisc, "htb") != 0 || (t->parent & 0xFFFF0000u) != (d->qhandle & 0xFFFF0000u))
            return -EOPNOTSUPP;
        if (!str_attr_is(kind, "u32") || !opt || !nested_all(opt, u32_opt_ok) || !nested_attr(opt, 7))
            return -EOPNOTSUPP;
        d->tfilters++;
        return 0;
    case 45:                            /* RTM_DELTFILTER */
        if (!d->tfilters)
            return -ENOENT;
        d->tfilters = 0;
        return 0;
    }
    return -EOPNOTSUPP;
}

static void qdisc_msg(struct out *o, int index)
{
    struct netdev *d = index == LO_INDEX ? 0 : nl_dev(index);
    struct tcmsg_k *t = begin(o, 36 /* RTM_NEWQDISC */, NLM_F_MULTI, sizeof *t);
    t->ifindex = index;
    t->handle = d ? d->qhandle : 0;
    t->parent = TC_H_ROOT;
    t->info = 2;                        /* (refcnt) */
    const char *k = qdisc_of(d);
    attr(o, 1, k, (uint32_t)strlen(k) + 1);
    end(o);
}

void nl_link_notice(struct netdev *d, int gone)
{
    struct ns *was = net_ctx;
    net_ctx = d->net;
    struct out *n = notice(GRP_LINK);
    if (n)
        link_msg(n, d->index, 0);
    notice_send(n, gone ? RTM_DELLINK : RTM_NEWLINK);
    net_ctx = was;
}

/* the network namespace a link message names, among the attributes at a's
   offset off (IFLA_NET_NS_PID, IFLA_NET_NS_FD): 1 and *ns, 0 none named, or
   a negative errno */
static const struct rtattr *attr_at(const struct rtattr *a, uint32_t off, uint16_t type, uint32_t need)
{
    while (off + sizeof *a <= a->len) {
        const struct rtattr *x = (const struct rtattr *)((const uint8_t *)a + off);
        if (x->len < sizeof *x || off + x->len > a->len)
            return 0;
        if ((x->type & 0x3fff) == type)
            return x->len >= sizeof *x + need ? x : 0;
        off += ALIGN4(x->len);
    }
    return 0;
}

static int link_ns(const uint32_t *pid, const uint32_t *fd, struct ns **ns)
{
    if (pid) {
        struct proc *p = proc_find_user((int)*pid);
        if (!p)
            return -ESRCH;
        *ns = ns_of(p, NS_NET);
        return 1;
    }
    if (fd) {
        struct file *f = fd_get((int)*fd);
        struct ns *n = f && f->kind == FILE_INODE ? ns_of_inode(f->inode) : 0;
        if (!n || n->kind != NS_NET)
            return f ? -EINVAL : -EBADF;
        *ns = n;
        return 1;
    }
    return 0;
}

/* ip link add A type veth peer name B: IFLA_LINKINFO's IFLA_INFO_DATA has
   VETH_INFO_PEER, a link message of the other end's (its name, address,
   MTU and namespace); none: a peer of any name, as Linux */
static int veth_new(const struct nlmsghdr *h, struct ns *net, const char *name, struct netdev **out)
{
    const struct rtattr *li = find_attr(h, sizeof(struct ifinfomsg), 18 /* IFLA_LINKINFO */, 0);
    const struct rtattr *data = li ? attr_at(li - 1, sizeof *li, 2 /* IFLA_INFO_DATA */, 0) : 0;
    const struct rtattr *peer = data ? attr_at(data, sizeof *data, 1 /* VETH_INFO_PEER */, sizeof(struct ifinfomsg)) : 0;
    struct ns *pnet = net_now();
    char pname[16] = "";
    const struct rtattr *mac = 0, *mtu = 0;
    if (peer) {
        uint32_t at = sizeof *peer + sizeof(struct ifinfomsg);
        const struct rtattr *a = attr_at(peer, at, IFLA_IFNAME, 1);
        if (a) {
            uint32_t n = a->len - (uint32_t)sizeof *a, k = 0;
            const char *s = (const char *)(a + 1);
            while (k < n && s[k])
                k++;
            if (k == 0 || k > 15)
                return -EINVAL;
            memcpy(pname, s, k);
            pname[k] = 0;
        }
        const struct rtattr *p = attr_at(peer, at, 19, 4), *f = attr_at(peer, at, 28, 4);
        int r = link_ns(p ? (const uint32_t *)(p + 1) : 0, f ? (const uint32_t *)(f + 1) : 0, &pnet);
        if (r < 0)
            return r;
        mac = attr_at(peer, at, IFLA_ADDRESS, 6);
        mtu = attr_at(peer, at, IFLA_MTU, 4);
        if (mtu && (*(const uint32_t *)(mtu + 1) < 68 || *(const uint32_t *)(mtu + 1) > ETH_MTU))
            return -EINVAL;
    }
    int err = veth_add(net, name, pnet, pname, out);
    if (err)
        return err;
    struct netdev *p = (*out)->priv;
    if (mac && !(((const uint8_t *)(mac + 1))[0] & 1))
        memcpy(p->mac, mac + 1, 6);
    if (mtu)
        p->mtu = (int)*(const uint32_t *)(mtu + 1);
    nl_link_notice(p, 0);
    return 0;
}

/* ip link add|set X type bridge SETTING...: d's settings; d 0: only looked
   at, before one is made. One not done here is refused (br_attr_ok), not
   said yes to: vlan_filtering 1 kept nobody apart */
static int br_settings(const struct nlmsghdr *h, struct netdev *d)
{
    static const struct { uint8_t type, len, which; } map[] = {     /* IFLA_BR_*, its bytes, br_attr_names' place */
        { 1, 4, 0 }, { 2, 4, 1 }, { 3, 4, 2 }, { 4, 4, 3 }, { 5, 4, 4 }, { 6, 2, 5 }, { 7, 1, 6 }, { 23, 1, 7 }, { 9, 2, 8 }, { 36, 1, 9 },
    };
    const struct rtattr *li = find_attr(h, sizeof(struct ifinfomsg), 18 /* IFLA_LINKINFO */, 0);
    const struct rtattr *data = li ? attr_at(li - 1, sizeof *li, 2 /* IFLA_INFO_DATA */, 0) : 0;
    for (unsigned k = 0; data && k < sizeof map / sizeof map[0]; k++) {
        const struct rtattr *a = attr_at(data, sizeof *data, map[k].type, map[k].len);
        if (!a)
            continue;
        uint32_t v = 0;
        memcpy((uint8_t *)&v + (CPU_BIG_ENDIAN ? 4 - map[k].len : 0), a + 1, map[k].len);
        if (!d && map[k].which == 4)
            continue;                   /* (STP: taken, its line in the log said once) */
        int e = br_attr_ok(map[k].which, v);
        if (e < 0)
            return e;
        uint64_t *at = d ? br_attr(d->index, map[k].which) : 0;
        if (at)
            *at = v;
    }
    return 0;
}

/* ip link add link D name X type vlan id N */
static int vlan_new(const struct nlmsghdr *h, const char *name, struct netdev **out)
{
    const struct rtattr *li = find_attr(h, sizeof(struct ifinfomsg), 18 /* IFLA_LINKINFO */, 0);
    const struct rtattr *data = li ? attr_at(li - 1, sizeof *li, 2 /* IFLA_INFO_DATA */, 0) : 0;
    const uint32_t *link = find_attr(h, sizeof(struct ifinfomsg), 5 /* IFLA_LINK */, 4);
    if (!data)
        return -EINVAL;
    const struct rtattr *id = attr_at(data, sizeof *data, 1, 2), *fl = attr_at(data, sizeof *data, 2, 8);
    const struct rtattr *proto = attr_at(data, sizeof *data, 5, 2);
    int p = proto ? ntohs(*(const uint16_t *)(proto + 1)) : 0x8100;
    if (p != 0x8100 && p != 0x88A8)
        return -EPROTONOSUPPORT;
    if (!id)
        return -EINVAL;
    if (*(const uint16_t *)(id + 1) >= 4095)
        return -ERANGE;
    if (fl && (((const uint32_t *)(fl + 1))[0] & ((const uint32_t *)(fl + 1))[1] & ~1u))
        return -EOPNOTSUPP;             /* (GVRP, MVRP, loose or bridge binding) */
    if (attr_at(data, sizeof *data, 3, 0) || attr_at(data, sizeof *data, 4, 0))
        return -EOPNOTSUPP;             /* (priority maps) */
    if (!link)
        return -EINVAL;
    struct netdev *d = nl_dev((int)*link);
    if (!d)
        return *link == LO_INDEX ? -EOPNOTSUPP : -ENODEV;
    const uint32_t *mtu = find_attr(h, sizeof(struct ifinfomsg), IFLA_MTU, 4);
    if (mtu && *mtu > (uint32_t)NETDEV_MTU(d))
        return -EINVAL;
    return vdev_add(name, d, p, *(const uint16_t *)(id + 1), out);
}

static int change_here(const struct nlmsghdr *h);

/* IFA_LABEL, into out ("": none, or the interface's own name); -EINVAL:
   too long */
static int addr_label(const struct nlmsghdr *h, const struct netdev *d, char out[16])
{
    memset(out, 0, 16);
    const char *l = find_attr(h, sizeof(struct ifaddrmsg), IFA_LABEL, 1);
    if (!l)
        return 0;
    uint32_t n = ((const struct rtattr *)l)[-1].len - (uint32_t)sizeof(struct rtattr), k = 0;
    while (k < n && l[k])
        k++;
    if (k > 15)
        return -EINVAL;
    memcpy(out, l, k);
    if (strcmp(out, d ? d->name : "lo") == 0)
        memset(out, 0, 16);
    return 0;
}

/* what a rule asks of a packet beside its mark (struct fib_rule), from a
   rule message; fh: its header */
static int rule_selectors(const struct nlmsghdr *h, const uint8_t *fh, int six, struct fib_rule *u)
{
    uint32_t len = six ? 16 : 4;
    const uint8_t *dst = find_attr(h, 12, FRA_DST, len), *src = find_attr(h, 12, FRA_SRC, len);
    if (fh[1] > len * 8 || fh[2] > len * 8 || (fh[1] && !dst) || (fh[2] && !src) || (fh[3] & 3))
        return -EINVAL;
    u->dst_len = fh[1], u->src_len = fh[2], u->tos = fh[3];
    for (int b = 0; b < fh[1]; b++)
        u->dst[b / 8] |= dst[b / 8] & (0x80 >> (b % 8));
    for (int b = 0; b < fh[2]; b++)
        u->src[b / 8] |= src[b / 8] & (0x80 >> (b % 8));
    for (int k = 0; k < 2; k++) {
        const char *n = find_attr(h, 12, k ? FRA_OIFNAME : FRA_IIFNAME, 1);
        uint32_t l = n ? ((const struct rtattr *)n)[-1].len - (uint32_t)sizeof(struct rtattr) : 0;
        while (l && !n[l - 1])
            l--;
        if (l > 15 || (n && !l))
            return -EINVAL;
        memcpy(k ? u->oif : u->iif, n, l);
    }
    const uint8_t *proto = find_attr(h, 12, FRA_IP_PROTO, 1);
    u->proto = proto ? *proto : 0;
    for (int k = 0; k < 2; k++) {
        const uint16_t *p = find_attr(h, 12, k ? FRA_DPORT_RANGE : FRA_SPORT_RANGE, 4);
        if (p && (!p[0] || p[1] == 0xFFFF || p[0] > p[1]))
            return -EINVAL;
        if (p)
            memcpy(k ? u->dport : u->sport, p, 4);
    }
    const uint32_t *uid = find_attr(h, 12, FRA_UID_RANGE, 8);
    if (uid && (uid[0] == 0xFFFFFFFFu || uid[1] == 0xFFFFFFFFu || uid[0] > uid[1]))
        return -EINVAL;
    if (uid)
        u->has_uid = 1, u->uid[0] = uid[0], u->uid[1] = uid[1];
    return 0;
}

/* ip neigh add, change, replace, del: IPv4's and IPv6's. Those set stay as
   set: permanent until deleted or the interface goes down */
static int neigh_change(const struct nlmsghdr *h)
{
    if (h->len < sizeof *h + 12)
        return -EINVAL;
    const uint8_t *m = (const uint8_t *)(h + 1);    /* struct ndmsg */
    int index, six = m[0] == AF_INET6_;
    uint16_t state;
    memcpy(&index, m + 4, 4);
    memcpy(&state, m + 8, 2);
    if (!six && m[0] != AF_INET)
        return -EOPNOTSUPP;             /* (a bridge's fdb) */
    if (m[10] & ~0x80)
        return -EOPNOTSUPP;             /* (NTF_PROXY: no proxy ARP; NTF_USE ..) */
    const uint8_t *dst = find_attr(h, 12, 1 /* NDA_DST */, six ? 16 : 4), *mac = find_attr(h, 12, 2 /* NDA_LLADDR */, 6);
    if (!dst)
        return -EINVAL;
    struct netdev *d = nl_dev(index);
    if (!d)
        return index == LO_INDEX ? -EOPNOTSUPP : index ? -ENODEV : -EINVAL;
    uint32_t ip = 0;
    if (!six) {
        memcpy(&ip, dst, 4);
        ip = ntohl(ip);
    }
    if (h->type == RTM_DELNEIGH)
        return six ? ip6_neigh_drop(d, dst) : arp_drop(d, ip);
    if (d->l3 || d->noarp)
        return -EOPNOTSUPP;
    if (!d->up)
        return -ENETDOWN;
    int there = 0;
    for (int i = 0, r, ix, st; !there; i++) {
        uint8_t a[16], hw[6];
        uint32_t a4 = 0;
        if ((r = six ? ip6_neigh_at(i, &ix, a, hw, &st) : arp_entry(i, &ix, &a4, hw, &st)) < 0)
            break;
        there = r && ix == index && (six ? memcmp(a, dst, 16) == 0 : a4 == ip);
    }
    if (there && (h->flags & 0x200))
        return -EEXIST;
    if (!there && !(h->flags & 0x400))
        return -ENOENT;
    if (!mac || (mac[0] & 1))
        return -EINVAL;
    if (state != 0x80 && state != 0x02 && state != 0x04 && state != 0x08 && state != 0x10)
        return -EOPNOTSUPP;             /* (NUD_PERMANENT; REACHABLE, STALE, DELAY, PROBE: known, may change) */
    return six ? ip6_neigh_set(d, dst, mac, state == 0x80) : arp_set(d, ip, mac, state == 0x80);
}

/* the route an address gives its subnet, deleted by itself (a DHCP client
   puts its own, with a metric, in its place) */
static int subnet_route_del(const struct fib_route *f)
{
    for (int i = 0; i < NETDEV_MAX; i++)
        for (struct ip4a *a = nl_used(i) && netdevs[i].up && (!f->oif || f->oif == netdevs[i].index) ? netdevs[i].a4 : 0; a;
             a = a->next)
            if (ip4_routed(a) && ip4_plen(a->mask) == f->plen && (a->peer & a->mask) == f->dst &&
                (!f->protocol || f->protocol == 2 /* RTPROT_KERNEL */) && (!f->metric || f->metric == a->metric) && (!f->prefsrc || f->prefsrc == a->ip)) {
                a->noroute = 1;
                return 0;
            }
    return -ESRCH;
}

/* what a new route asks for that nothing here does: refused, not dropped
   (several gateways, tunnels, a TOS or source of its own, metrics but mtu,
   advmss and hoplimit); those three out */
static int route_extras(const struct nlmsghdr *h, uint16_t *mtu, uint16_t *advmss, uint8_t *hops)
{
    const struct rtmsg *r = (const void *)(h + 1);
    static const uint8_t no[] = { 9 /* MULTIPATH */, 11 /* FLOW */, 18 /* VIA */, 22 /* ENCAP */ };
    for (unsigned i = 0; i < sizeof no; i++)
        if (find_attr(h, sizeof *r, no[i], 0))
            return -EOPNOTSUPP;
    if (r->tos || r->src_len)
        return -EOPNOTSUPP;
    const struct rtattr *m = find_attr(h, sizeof *r, RTA_METRICS, 0);
    if (!m)
        return 0;
    m--;
    for (uint32_t at = sizeof *m; at + sizeof *m <= m->len;) {
        const struct rtattr *a = (const struct rtattr *)((const uint8_t *)m + at);
        if (a->len < sizeof *a || at + a->len > m->len)
            return -EINVAL;
        if (a->len != sizeof *a + 4)
            return -EINVAL;
        uint32_t v = *(const uint32_t *)(a + 1);
        int t = a->type & 0x3FFF;
        if (t == RTAX_MTU)
            *mtu = (uint16_t)(v > 65535 - 15 ? 65535 - 15 : v);     /* (Linux's most) */
        else if (t == RTAX_ADVMSS)
            *advmss = (uint16_t)(v > 65535 - 40 ? 65535 - 40 : v);
        else if (t == RTAX_HOPLIMIT)
            *hops = (uint8_t)(v > 255 ? 255 : v);
        else if (v)
            return -EOPNOTSUPP;
        at += ALIGN4(a->len);
    }
    return *mtu && *mtu < 68 ? -EINVAL : 0;     /* (less than IPv4's least: nothing would go) */
}

/* RTM_NEWADDR, IPv4 */
static int addr4_new(const struct nlmsghdr *h, const struct ifaddrmsg *m)
{
    const uint32_t *local = find_attr(h, sizeof *m, IFA_LOCAL, 4), *peer = find_attr(h, sizeof *m, IFA_ADDRESS, 4);
    const uint32_t *bc = find_attr(h, sizeof *m, IFA_BROADCAST, 4), *ci = find_attr(h, sizeof *m, IFA_CACHEINFO, 16);
    const uint32_t *fl = find_attr(h, sizeof *m, IFA_FLAGS, 4), *met = find_attr(h, sizeof *m, IFA_RT_PRIORITY, 4);
    const uint8_t *proto = find_attr(h, sizeof *m, IFA_PROTO, 1);
    int index = (int)m->index, excl = (h->flags & 0x200) != 0, replace = (h->flags & 0x100) != 0;
    struct netdev *d = index == LO_INDEX ? 0 : nl_dev(index);
    if (index != LO_INDEX && !d)
        return -ENODEV;
    if (!local)
        local = peer;
    if (!local || m->prefixlen > 32)
        return -EINVAL;
    struct ip4a a;
    memset(&a, 0, sizeof a);
    a.ip = ntohl(*local);
    a.peer = peer ? ntohl(*peer) : a.ip;
    a.mask = ip4_mask(m->prefixlen);
    a.bcast = bc ? ntohl(*bc) : 0;
    a.scope = m->scope;
    a.metric = met ? *met : 0;
    a.proto = proto ? *proto : 0;
    uint32_t f = fl ? *fl : m->flags;
    if (f & 0x400)
        return -EOPNOTSUPP;             /* (IFA_F_MCAUTOJOIN: a group joined with the address) */
    a.noprefix = (f & 0x200) != 0;
    if (!a.ip)
        return 0;                       /* (as Linux: nothing is added) */
    if (ci && (ci[0] != 0xFFFFFFFFu || ci[1] != 0xFFFFFFFFu)) {
        if (!ci[1] || ci[0] > ci[1])
            return -EINVAL;
        if (!d)
            return -EOPNOTSUPP;         /* (lo's stay) */
        a.valid = ci[1] == 0xFFFFFFFFu ? 0 : ticks + (uint64_t)ci[1] * HZ;
        a.pref = ci[0] == 0xFFFFFFFFu ? 0 : ticks + (uint64_t)ci[0] * HZ;
    }
    int e = addr_label(h, d, a.label);
    if (e)
        return e;
    if (!d && a.ip == lo_a4.ip) {
        if (a.mask != lo_a4.mask)
            return -EOPNOTSUPP;
        if (LO_ADDR)
            return excl || !replace ? -EEXIST : 0;
        LO_ADDR = 1;
        nl_addr4_notice(LO_INDEX, &lo_a4, 0);
        return 0;
    }
    return ip4_add(index, &a, excl, replace);
}

/* RTM_DELADDR, IPv4: the first that agrees with all that is said of it */
static int addr4_del(const struct nlmsghdr *h, const struct ifaddrmsg *m)
{
    const uint32_t *local = find_attr(h, sizeof *m, IFA_LOCAL, 4), *peer = find_attr(h, sizeof *m, IFA_ADDRESS, 4);
    int index = (int)m->index;
    struct netdev *d = index == LO_INDEX ? 0 : nl_dev(index);
    struct ip4a **list = ip4_list(index);
    if (!list)
        return -ENODEV;
    char label[16];
    int e = addr_label(h, d, label), labelled = find_attr(h, sizeof *m, IFA_LABEL, 1) != 0;
    if (e)
        return e;
    if (!d && LO_ADDR && (!local || ntohl(*local) == lo_a4.ip) &&
        (!peer || (m->prefixlen == 8 && ntohl(*peer) >> 24 == 127) || (!local && ntohl(*peer) == lo_a4.ip)) && !label[0]) {
        LO_ADDR = 0;
        nl_addr4_notice(LO_INDEX, &lo_a4, 1);
        return 0;
    }
    for (struct ip4a *a = *list; a; a = a->next) {
        if (local && ntohl(*local) != a->ip)
            continue;
        if (labelled && strcmp(label, a->label) != 0)
            continue;
        if (peer && (ip4_mask(m->prefixlen) != a->mask || !ip4_in(a, ntohl(*peer))))
            continue;
        ip4_del(index, a);
        return 0;
    }
    return -EADDRNOTAVAIL;
}

/* a change; 0 or a negative errno (a link made in or moved to another
   namespace: the rest of its message is done there, change_here sets net_ctx) */
static int change(const struct nlmsghdr *h)
{
    struct ns *was = net_ctx;
    int r = change_here(h);
    net_ctx = was;
    return r;
}

static int change_here(const struct nlmsghdr *h)
{
    if (!capable(CAP_NET_ADMIN))
        return -EPERM;
    switch (h->type) {
    case 36: case 37: case 40: case 44: case 45:    /* tc: qdiscs, classes, filters */
        return tc_change(h);
    case RTM_NEWLINK:
    case RTM_SETLINK: {
        if (h->len < sizeof *h + sizeof(struct ifinfomsg))
            return -EINVAL;
        struct ifinfomsg ic = *(const struct ifinfomsg *)(h + 1), *i = &ic;
        char want[16];
        int got = ifname_attr(h, sizeof *i, want);
        if (got < 0)
            return got;
        int bridge = link_kind_is(h, sizeof *i, "bridge"), bre = bridge ? br_settings(h, 0) : 0;
        if (bre < 0)
            return bre;
        struct ns *to = 0;
        int nsr = link_ns(find_attr(h, sizeof *i, 19 /* IFLA_NET_NS_PID */, 4),
                          find_attr(h, sizeof *i, 28 /* IFLA_NET_NS_FD */, 4), &to);
        if (nsr < 0)
            return nsr;
        if (i->index == 0) {
            /* named, not numbered: that one (ip link set NAME ...). None
               such: a new one, of a kind (IFLA_LINKINFO: veth, bridge,
               dummy, vlan; others: EOPNOTSUPP, as Linux without the
               kind's module); else ENODEV */
            struct netdev *d = got ? nl_dev_name(want) : 0;
            if (h->type == RTM_NEWLINK && (h->flags & 0x200 /* NLM_F_EXCL */) &&
                (d || (got && strcmp(want, "lo") == 0)))
                return -EEXIST;         /* (ip link add of one there) */
            if (got && strcmp(want, "lo") == 0)
                i->index = LO_INDEX;
            else if (d)
                i->index = d->index;
            else if (h->type != RTM_NEWLINK || !find_attr(h, sizeof *i, 18 /* IFLA_LINKINFO */, 0))
                return -ENODEV;
            else if (link_kind_is(h, sizeof *i, "veth")) {
                struct netdev *nv;
                int err = veth_new(h, to ? to : net_now(), got ? want : 0, &nv);
                if (err)
                    return err;
                i->index = nv->index;
                if (to)
                    net_ctx = to;
                to = 0;
            } else if (link_kind_is(h, sizeof *i, "dummy") || link_kind_is(h, sizeof *i, "vlan")) {
                struct netdev *nv;
                int vl = link_kind_is(h, sizeof *i, "vlan");
                if (to && vl)
                    return -EOPNOTSUPP; /* (made here, then moved) */
                if (to)
                    net_ctx = to;
                to = 0;
                int err = vl ? vlan_new(h, got ? want : 0, &nv) : vdev_add(got ? want : 0, 0, 0, 0, &nv);
                if (err)
                    return err;
                i->index = nv->index;
            } else if (!link_kind_is(h, sizeof *i, "bridge"))
                return -EOPNOTSUPP;
            else if (!got)
                return -EOPNOTSUPP;     /* (unnamed: not here) */
            else {
                if (to)
                    net_ctx = to;       /* (made there) */
                to = 0;
                struct netdev *nb;
                int err = br_add(want, &nb);
                if (err)
                    return err;
                i->index = nb->index;
            }
            got = 0;                    /* (the name found it: no rename) */
        }
        if (to && to != net_now()) {    /* ip link set X netns N, a new name for there with it */
            struct netdev *d = nl_dev(i->index);
            if (!d)
                return i->index == LO_INDEX ? -EINVAL : -ENODEV;
            struct out *gone = notice(GRP_LINK);
            if (gone)
                link_msg(gone, d->index, 0);
            int err = netdev_move(d, to, got ? want : 0, 0);
            if (err) {
                kfree(gone);
                return err;
            }
            notice_send(gone, RTM_DELLINK);
            net_ctx = to;
            got = 0;
            nl_link_notice(d, 0);
        }
        if (got) {                      /* the name first, then the flags (as Linux) */
            int err = rename_dev(i->index, want);
            if (err)
                return err;
        }
        const uint8_t *mac = find_attr(h, sizeof *i, IFLA_ADDRESS, 6);
        if (mac) {
            const struct rtattr *a = (const struct rtattr *)mac - 1;
            if (a->len - sizeof *a != 6)
                return -EINVAL;
            int err = set_mac(i->index, mac);
            if (err)
                return err;
        }
        const uint32_t *mtu = find_attr(h, sizeof *i, IFLA_MTU, 4);
        if (mtu) {
            int err = set_mtu(i->index, (int)*mtu);
            if (err)
                return err;
        }
        if (i->index == LO_INDEX) {
            if (i->change & IFF_UP || (i->change == 0 && i->flags))
                lo_set_up(i->flags & IFF_UP);
            return 0;
        }
        struct netdev *d = nl_dev(i->index);
        if (!d)
            return -ENODEV;
        if (bridge && d->bridge)
            br_settings(h, d);
        const uint32_t *master = find_attr(h, sizeof *i, 10 /* IFLA_MASTER */, 4);
        if (master) {                   /* ip link set X master BR / nomaster */
            struct netdev *br = *master ? nl_dev((int)*master) : 0;
            int err = !*master ? br_release(d) : br ? br_enslave(br, d) : -ENODEV;
            if (err)
                return err;
        }
        /* a mask of 0 is all of them, but flags and mask both 0: leave them (as Linux) */
        if (i->change & IFF_UP || (i->change == 0 && i->flags)) {
            if ((i->flags & IFF_UP) && lower_down(d))
                return -ENETDOWN;
            netdev_set_up(d, i->flags & IFF_UP);
        }
        return 0;
    }
    case RTM_DELLINK: {                 /* ip link del: a bridge, a veth pair, a TUN or TAP; the others' drivers keep them */
        if (h->len < sizeof *h + sizeof(struct ifinfomsg))
            return -EINVAL;
        const struct ifinfomsg *i = (const void *)(h + 1);
        char want[16];
        int got = ifname_attr(h, sizeof *i, want);
        if (got < 0)
            return got;
        struct netdev *d = i->index ? nl_dev(i->index) : got ? nl_dev_name(want) : 0;
        if (!d)
            return i->index == LO_INDEX || (got && strcmp(want, "lo") == 0) ? -EOPNOTSUPP : -ENODEV;
        return d->veth ? veth_del(d) : d->dummy || d->vlan_proto ? vdev_del(d) : tun_is(d) ? tun_del(d) : br_del(d);
    }
    case RTM_NEWADDR:
    case RTM_DELADDR: {
        if (h->len < sizeof *h + sizeof(struct ifaddrmsg))
            return -EINVAL;
        const struct ifaddrmsg *a = (const void *)(h + 1);
        if (a->family == AF_INET6_) {
            const uint8_t *v6 = find_attr(h, sizeof *a, IFA_LOCAL, 16);
            if (!v6)
                v6 = find_attr(h, sizeof *a, IFA_ADDRESS, 16);
            if (!v6)
                return -EINVAL;
            if (a->index == LO_INDEX)       /* (lo: ::1 alone, there while lo is up) */
                return in6_eq(v6, in6_loopback) ? (h->type == RTM_NEWADDR ? -EEXIST : -EOPNOTSUPP) : -EOPNOTSUPP;
            if (!nl_dev((int)a->index))
                return -ENODEV;
            if (h->type == RTM_DELADDR)
                return ip6_addr_del((int)a->index, v6, a->prefixlen ? a->prefixlen : -1);
            if ((h->flags & 0x200 /* NLM_F_EXCL */) && ip6_addr_on((int)a->index, v6))
                return -EEXIST;         /* (ip addr add of one that is there: as IPv4's) */
            const uint32_t *ci = find_attr(h, sizeof *a, 6, 16);     /* IFA_CACHEINFO: preferred, valid */
            const uint32_t *fl = find_attr(h, sizeof *a, 8, 4);      /* IFA_FLAGS */
            int nodad = (fl ? *fl : a->flags) & 0x02;                /* IFA_F_NODAD */
            return ip6_addr_add((int)a->index, v6, a->prefixlen, 0x80 | nodad, ci ? ci[1] : 0xFFFFFFFFu,
                                ci ? ci[0] : 0xFFFFFFFFu);
        }
        if (a->family != AF_INET)
            return -EAFNOSUPPORT;
        return h->type == RTM_NEWADDR ? addr4_new(h, a) : addr4_del(h, a);
    }
    case RTM_NEWRULE:
    case RTM_DELRULE: {
        if (h->len < sizeof *h + 12)
            return -EINVAL;
        const uint8_t *fh = (const uint8_t *)(h + 1);   /* struct fib_rule_hdr */
        if (fh[0] != AF_INET && fh[0] != AF_INET6_)
            return -EAFNOSUPPORT;
        int six = fh[0] == AF_INET6_;
        const uint32_t *prio = find_attr(h, 12, FRA_PRIORITY, 4);
        const uint32_t *tab = find_attr(h, 12, FRA_TABLE, 4);
        const uint32_t *mark = find_attr(h, 12, FRA_FWMARK, 4);
        const uint32_t *mask = find_attr(h, 12, FRA_FWMASK, 4);
        const uint32_t *sup = find_attr(h, 12, FRA_SUPPRESS_PREFIXLEN, 4);
        const uint8_t *proto = find_attr(h, 12, FRA_PROTOCOL, 1);
        /* what is not known here (goto, l3mdev, a tunnel's id...) would make
           the rule match what it was not to: refused */
        for (uint32_t at = (uint32_t)sizeof *h + 12; at + sizeof(struct rtattr) <= h->len;) {
            const struct rtattr *x = (const struct rtattr *)((const uint8_t *)h + at);
            if (x->len < sizeof *x || at + x->len > h->len)
                return -EINVAL;
            int t = x->type & 0x3fff;
            if (t > 24 || !(FRA_KNOWN >> t & 1))
                return -EOPNOTSUPP;
            at += ALIGN4(x->len);
        }
        struct fib_rule u;
        memset(&u, 0, sizeof u);
        u.action = fh[7];
        u.protocol = proto ? *proto : 0;
        u.table = tab ? *tab : fh[4];
        uint32_t rule_fl;
        memcpy(&rule_fl, fh + 8, 4);
        u.invert = (rule_fl & 2) != 0;
        u.fwmark = mark ? *mark : 0;
        u.fwmask = mask ? *mask : mark ? 0xFFFFFFFFu : 0;
        u.suppress_plen = sup ? (int)*sup : -1;
        u.prio = prio ? *prio : 0;
        int e = rule_selectors(h, fh, six, &u);
        if (e)
            return e;
        if (h->type == RTM_DELRULE)
            return fib_rule_del(&u, (prio ? FRH_PRIO : 0) | (u.table ? FRH_TABLE : 0) | (mark ? FRH_MARK : 0) |
                                    (u.action ? FRH_ACTION : 0) | (sup ? FRH_SUPPRESS : 0), six);
        if (!u.action)
            u.action = FR_TO_TBL;
        if (u.action != FR_TO_TBL && u.action != FR_BLACKHOLE && u.action != FR_UNREACHABLE && u.action != FR_PROHIBIT)
            return -EINVAL;
        if (u.action == FR_TO_TBL && !u.table)
            return -EINVAL;
        if (!prio) {                    /* (none: just above the first after 0, as Linux) */
            const struct fib_rule *a = fib_rule_at(1, six);
            u.prio = a && a->prio > 0 ? a->prio - 1 : 0;
        }
        return fib_rule_add(&u, (h->flags & 0x200) != 0, six);
    }
    case RTM_NEWNEIGH:
    case RTM_DELNEIGH:
        return neigh_change(h);
    case RTM_NEWNEXTHOP:
    case RTM_DELNEXTHOP: {
        if (h->len < sizeof *h + 8)
            return -EINVAL;
        if (h->type == RTM_NEWNEXTHOP)
            return nh_new(h);
        const uint32_t *id = find_attr(h, 8, NHA_ID, 4);
        if (!id || !*id)
            return -EINVAL;
        struct nexthop *n = nh_find(*id);
        if (!n)
            return -ENOENT;
        nh_del(n);
        return 0;
    }
    case RTM_NEWROUTE:
    case RTM_DELROUTE: {
        if (h->len < sizeof *h + sizeof(struct rtmsg))
            return -EINVAL;
        const struct rtmsg *r = (const void *)(h + 1);
        /* by a nexthop object: its gateway and interface, not the route's own */
        const uint32_t *nhid = find_attr(h, sizeof *r, RTA_NH_ID, 4);
        const struct nexthop *nh = nhid && *nhid ? nh_find(*nhid) : 0;
        if (nhid && h->type == RTM_NEWROUTE &&
            (!nh || nh->family != r->family || find_attr(h, sizeof *r, RTA_OIF, 0) || find_attr(h, sizeof *r, RTA_GATEWAY, 0)))
            return -EINVAL;
        uint16_t rmtu = 0, advmss = 0;
        uint8_t hops = 0;
        int xe = h->type == RTM_NEWROUTE ? route_extras(h, &rmtu, &advmss, &hops) : 0;
        if (xe)
            return xe;
        if (r->family == AF_INET6_) {
            struct ip6_route_info f;
            memset(&f, 0, sizeof f);
            f.mtu = rmtu, f.advmss = advmss, f.hops = hops;
            const uint8_t *d6 = find_attr(h, sizeof *r, RTA_DST, 16), *g6 = find_attr(h, sizeof *r, RTA_GATEWAY, 16);
            const uint32_t *o6 = find_attr(h, sizeof *r, RTA_OIF, 4), *t6 = find_attr(h, sizeof *r, RTA_TABLE, 4);
            const uint32_t *m6 = find_attr(h, sizeof *r, RTA_PRIORITY, 4);
            if (r->dst_len > 128 || (r->dst_len && !d6))
                return -EINVAL;
            f.plen = r->dst_len;
            if (d6)
                for (int b = 0; b < r->dst_len; b++)
                    if (d6[b / 8] & (0x80 >> (b % 8)))
                        f.dst[b / 8] |= (uint8_t)(0x80 >> (b % 8));
            if (g6)
                memcpy(f.gw, g6, 16);
            f.type = r->type ? r->type : RTN_UNICAST;
            f.protocol = r->protocol ? r->protocol : 3;
            f.index = o6 ? (int)*o6 : 0;
            f.table = t6 ? *t6 : r->table ? r->table : 254;
            f.metric = m6 ? *m6 : 1024;     /* (Linux's default for IPv6) */
            if (f.type != RTN_UNICAST && f.type != RTN_BLACKHOLE && f.type != RTN_UNREACHABLE && f.type != RTN_PROHIBIT &&
                f.type != RTN_THROW)
                return -EOPNOTSUPP;
            const uint32_t *exp = find_attr(h, sizeof *r, RTA_EXPIRES, 4);
            const uint8_t *s6 = find_attr(h, sizeof *r, RTA_PREFSRC, 16);
            f.expires = exp ? *exp : 0;
            if (s6)
                memcpy(f.src, s6, 16);
            f.nh_id = nhid ? *nhid : 0;
            if (nh) {
                memcpy(f.gw, nh->gw, 16);
                f.index = nh->oif;
                if (nh->blackhole)
                    f.type = RTN_BLACKHOLE;
            }
            if (h->type == RTM_DELROUTE) {
                f.protocol = r->protocol;
                if (!m6)
                    f.metric = 0;           /* (any) */
                return ip6_route_del(&f);
            }
            if (s6 && !ip6_is_ours(s6))
                return -EINVAL;
            if (f.type == RTN_UNICAST && !f.index && g6) {      /* by gateway alone: the interface its prefix is on */
                uint8_t hop[16];
                int err;
                struct netdev *gd = ip6_route(g6, 0, hop, &err);
                if (!gd)
                    return -ENETUNREACH;
                f.index = gd->index;
            }
            if (f.type == RTN_UNICAST && (!f.index || !nl_dev(f.index)))
                return -ENODEV;
            return ip6_route_add(&f, (h->flags & 0x100) != 0, (h->flags & 0x200) != 0);   /* NLM_F_REPLACE, NLM_F_EXCL */
        }
        if (r->family != AF_INET)
            return -EAFNOSUPPORT;
        const uint32_t *gw = find_attr(h, sizeof *r, RTA_GATEWAY, 4);
        const uint32_t *oif = find_attr(h, sizeof *r, RTA_OIF, 4);
        const uint32_t *tab = find_attr(h, sizeof *r, RTA_TABLE, 4);
        const uint32_t *dst = find_attr(h, sizeof *r, RTA_DST, 4);
        const uint32_t *met = find_attr(h, sizeof *r, RTA_PRIORITY, 4);
        const uint32_t *src = find_attr(h, sizeof *r, RTA_PREFSRC, 4);
        uint32_t table = tab ? *tab : r->table ? r->table : 254;
        if (r->dst_len > 32)
            return -EINVAL;
        /* main's default route by a gateway, unmetered: netif's, as before
           (DHCP's); anything else: the tables (net/fib.c) */
        struct fib_route plain;             /* ("default" in the table: with a source or no gateway) */
        memset(&plain, 0, sizeof plain);
        plain.table = 254;
        int bare = table == 254 && r->dst_len == 0 && !(met && *met);
        int classic = bare && (h->type == RTM_DELROUTE ? net_nif()->gw && (!gw || ntohl(*gw) == net_nif()->gw) &&
                                                             (!oif || (int)*oif == net_nif()->gw_index)
                                                       : gw && r->type <= 1 && !src);
        if (nhid || rmtu || advmss || hops)
            classic = 0;
        if (!classic) {
            struct fib_route f;
            memset(&f, 0, sizeof f);
            f.plen = r->dst_len;
            f.dst = dst ? ntohl(*dst) : 0;
            if (f.dst & ~ip4_mask(f.plen))
                return -EINVAL;         /* (bits past the prefix: as Linux) */
            f.gw = gw ? ntohl(*gw) : 0;
            f.prefsrc = src ? ntohl(*src) : 0;
            f.table = table;
            f.metric = met ? *met : 0;
            f.oif = oif ? (int)*oif : 0;
            f.type = r->type ? r->type : RTN_UNICAST;
            f.scope = r->scope;
            f.protocol = r->protocol;
            f.mtu = rmtu, f.advmss = advmss, f.hops = hops;
            f.nh_id = nhid ? *nhid : 0;
            if (nh) {
                f.gw = (uint32_t)nh->gw[0] << 24 | (uint32_t)nh->gw[1] << 16 | (uint32_t)nh->gw[2] << 8 | nh->gw[3];
                f.oif = nh->oif;
                f.type = nh->blackhole ? RTN_BLACKHOLE : RTN_UNICAST;
            }
            if (h->type == RTM_DELROUTE) {
                int e = fib_route_del(&f, !met);
                return e == -ESRCH && table == 254 && !f.gw ? subnet_route_del(&f) : e;
            }
            if (f.prefsrc && !net_is_ours(f.prefsrc))
                return -EINVAL;
            if (f.type != RTN_UNICAST && f.type != RTN_BLACKHOLE && f.type != RTN_UNREACHABLE &&
                f.type != RTN_PROHIBIT && f.type != RTN_THROW)
                return -EINVAL;
            if (f.type == RTN_UNICAST) {
                if (f.gw && !f.oif) {   /* the gateway's interface: the one on its subnet */
                    uint32_t hop;
                    struct netdev *gd = net_route(f.gw, &hop);
                    if (!gd || hop != f.gw)
                        return -ENETUNREACH;
                    f.oif = gd->index;
                }
                if (!f.oif || !nl_dev(f.oif))
                    return -ENODEV;
            }
            if (bare && net_nif()->gw) {    /* (the one without a source: in its place) */
                if (!(h->flags & 0x100))
                    return -EEXIST;
                net_nif()->gw = 0;
                net_nif()->gw_index = 0;
            }
            return fib_route_add(&f, (h->flags & 0x100) != 0, (h->flags & 0x200) != 0);
        }
        if (h->type == RTM_DELROUTE) {
            net_nif()->gw = 0;
            net_nif()->gw_index = 0;
            return 0;
        }
        if (h->flags & 0x200) {         /* NLM_F_EXCL: one there already */
            int there = net_nif()->gw != 0;
            for (int i = 0; i < 256; i++) {
                const struct fib_route *f = fib_route_at(i);
                there |= f && f->table == 254 && !f->plen && !f->metric;
            }
            if (there)
                return -EEXIST;
        }
        int e = set_gateway(ntohl(*gw), oif ? (int)*oif : 0);
        if (!e)
            fib_route_del(&plain, 0);
        return e;
    }
    }
    return -EOPNOTSUPP;
}

/* a request (one or more messages) sent to the kernel */
/* ---- generic netlink (NETLINK_GENERIC): only its controller, nlctrl.
   A family looked up by name or id that is not there (nl80211: no Wi-Fi)
   is ENOENT, as Linux's without the module; dhcpcd asks so at start, to
   tell a wireless interface, and wpa_supplicant and iw will too. ---- */
#define GENL_ID_CTRL            0x10
#define CTRL_CMD_NEWFAMILY      1
#define CTRL_CMD_GETFAMILY      3
#define CTRL_ATTR_FAMILY_ID     1
#define CTRL_ATTR_FAMILY_NAME   2
#define CTRL_ATTR_VERSION       3
#define CTRL_ATTR_HDRSIZE       4
#define CTRL_ATTR_MAXATTR       5
#define CTRL_ATTR_MCAST_GROUPS  7
#define CTRL_ATTR_MCAST_GRP_NAME 1
#define CTRL_ATTR_MCAST_GRP_ID  2
#define GENL_CTRL_NOTIFY_GROUP  0x10    /* nlctrl's "notify" group: its id, as Linux's (the family's) */

/* a nested attribute opened at o->len; nest_end gives it its length */
static uint32_t nest_begin(struct out *o, uint16_t type)
{
    uint32_t at = o->len;
    struct rtattr *a = (struct rtattr *)(o->buf + at);
    a->len = sizeof *a;
    a->type = type | 0x8000;            /* NLA_F_NESTED */
    o->len += sizeof *a;
    return at;
}

static void nest_end(struct out *o, uint32_t at)
{
    ((struct rtattr *)(o->buf + at))->len = (uint16_t)(o->len - at);
}

static void ctrl_family(struct out *o, uint16_t flags)
{
    uint8_t *g = begin(o, GENL_ID_CTRL, flags, 4);
    g[0] = CTRL_CMD_NEWFAMILY;
    g[1] = 2;                           /* (the controller's version) */
    uint16_t id = GENL_ID_CTRL;
    attr(o, CTRL_ATTR_FAMILY_ID, &id, 2);
    attr(o, CTRL_ATTR_FAMILY_NAME, "nlctrl", 7);
    attr32(o, CTRL_ATTR_VERSION, 2);
    attr32(o, CTRL_ATTR_HDRSIZE, 0);
    attr32(o, CTRL_ATTR_MAXATTR, 10);
    /* its multicast groups: "notify" (families coming and going: none
       here do, so nothing is sent to it; sd-netlink and libnl join it) */
    uint32_t groups = nest_begin(o, CTRL_ATTR_MCAST_GROUPS);
    uint32_t one = nest_begin(o, 1);
    attr(o, CTRL_ATTR_MCAST_GRP_NAME, "notify", 7);
    attr32(o, CTRL_ATTR_MCAST_GRP_ID, GENL_CTRL_NOTIFY_GROUP);
    nest_end(o, one);
    nest_end(o, groups);
    end(o);
}

/* ---- sock_diag (NETLINK_SOCK_DIAG): unix_diag, one socket by its inode
   (systemd's af_unix_get_qlen: a listener's queue). Other families, and
   dumps (ss -x), ENOENT/EOPNOTSUPP. ---- */
#define SOCK_DIAG_BY_FAMILY 20
#define UDIAG_SHOW_RQLEN    0x10
#define UNIX_DIAG_RQLEN     4

struct unix_diag_req_k {
    uint8_t family, protocol;
    uint16_t pad;
    uint32_t states, ino, show;
    uint32_t cookie[2];
};

static void diag_request(struct out *o, const struct nlmsghdr *h)
{
    if (h->type != SOCK_DIAG_BY_FAMILY || h->len < sizeof *h + sizeof(struct unix_diag_req_k)) {
        reply_error(o, h, -EINVAL);
        return;
    }
    struct unix_diag_req_k q;
    memcpy(&q, h + 1, sizeof q);
    if (q.family != AF_UNIX) {
        reply_error(o, h, -ENOENT);     /* (as Linux without that family's module) */
        return;
    }
    if (h->flags & NLM_F_DUMP) {
        reply_error(o, h, -EOPNOTSUPP);
        return;
    }
    struct unix_diag_info d;
    uint64_t cookie = (uint64_t)q.cookie[0] | (uint64_t)q.cookie[1] << 32;
    int err = unix_diag_find(q.ino, cookie, &d);
    if (err) {
        reply_error(o, h, err);
        return;
    }
    uint8_t *m = begin(o, SOCK_DIAG_BY_FAMILY, 0, 16);     /* struct unix_diag_msg */
    m[0] = AF_UNIX;
    m[1] = d.type;
    m[2] = d.state;
    memcpy(m + 4, &q.ino, 4);
    uint32_t c[2] = { (uint32_t)d.cookie, (uint32_t)(d.cookie >> 32) };
    memcpy(m + 8, c, 8);
    if (q.show & UDIAG_SHOW_RQLEN) {
        uint32_t rq[2] = { d.rq, d.wq };
        attr(o, UNIX_DIAG_RQLEN, rq, 8);
    }
    end(o);
    if (h->flags & NLM_F_ACK)
        reply_error(o, h, 0);
}

/* ---- nftables (NETLINK_NETFILTER, subsystem NFNL_SUBSYS_NFTABLES) ----
   Built without the unit NFTABLES (net/nft.c), there is no packet filter, so the ruleset is empty, and says so: dumps
   of tables, chains, rules, sets, objects and flowtables are empty, the
   generation is told. Every change is refused (EOPNOTSUPP; deleting what
   is not there ENOENT): a firewall taken and not enforced would be a lie
   a system trusts. systemd-networkd opens the socket at start and uses it
   only for IPMasquerade= and NFTSet=; nft(8) lists an empty ruleset. */

#define NFNL_SUBSYS_NFTABLES 10
#define NFNL_MSG_BATCH_BEGIN 16
#define NFNL_MSG_BATCH_END   17
#define NFT_MSG_GETGEN 16
#define NFT_MSG_NEWGEN 15
#define NFTA_GEN_ID 1
#define NFTA_GEN_PROC_PID 2
#define NFTA_GEN_PROC_NAME 3

static void nft_gen(struct out *o)
{
    uint8_t *g = begin(o, NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_NEWGEN, 0, 4);
    g[0] = 0;                           /* AF_UNSPEC */
    g[1] = 0;                           /* NFNETLINK_V0 */
    g[2] = 0;
    g[3] = 1;                           /* res_id: the generation's low 16 bits, big-endian */
    attr32(o, NFTA_GEN_ID, htonl(1));
    attr32(o, NFTA_GEN_PROC_PID, htonl((uint32_t)current->pid));
    attr(o, NFTA_GEN_PROC_NAME, current->name, (uint32_t)strlen(current->name) + 1);
    end(o);
}

static void nfnl_request(struct out *o, const struct nlmsghdr *h)
{
    if (h->type == NLMSG_NOOP)
        return;
    if (!capable(CAP_NET_ADMIN)) {      /* (as Linux: every nfnetlink message) */
        reply_error(o, h, -EPERM);
        return;
    }
    if (h->type == NFNL_MSG_BATCH_BEGIN || h->type == NFNL_MSG_BATCH_END) {
        uint16_t res = h->len >= sizeof *h + 4 ? (uint16_t)(((const uint8_t *)(h + 1))[2] << 8 |
                                                            ((const uint8_t *)(h + 1))[3]) : 0;
        if (h->type == NFNL_MSG_BATCH_BEGIN && res != NFNL_SUBSYS_NFTABLES)
            reply_error(o, h, -EINVAL);
        else if (h->flags & NLM_F_ACK)
            reply_error(o, h, 0);
        return;
    }
    if (h->type >> 8 != NFNL_SUBSYS_NFTABLES || h->len < sizeof *h + 4) {
        reply_error(o, h, -EINVAL);
        return;
    }
    int msg = h->type & 0xFF;
    switch (msg) {
    case NFT_MSG_GETGEN:
        nft_gen(o);
        break;
    case 1: case 4: case 7: case 10: case 13: /* GETTABLE, GETCHAIN, GETRULE, GETSET, GETSETELEM */
    case 19: case 21: case 23:                /* GETOBJ, GETOBJ_RESET, GETFLOWTABLE */
        if ((h->flags & NLM_F_DUMP) == NLM_F_DUMP)
            done(o);                    /* none */
        else
            reply_error(o, h, -ENOENT);
        return;
    case 2: case 5: case 8: case 11: case 14: /* DELTABLE, DELCHAIN, DELRULE, DELSET, DELSETELEM */
    case 20: case 24:                         /* DELOBJ, DELFLOWTABLE */
        reply_error(o, h, -ENOENT);     /* nothing there to delete */
        return;
    case 26: case 27: case 28: case 29: case 30: case 31: case 32: /* DESTROY*: absent is fine */
        if (h->flags & NLM_F_ACK)
            reply_error(o, h, 0);
        return;
    default:                            /* NEW*: no filter to take them */
        reply_error(o, h, -EOPNOTSUPP);
        return;
    }
    if (h->flags & NLM_F_ACK)
        reply_error(o, h, 0);
}

static void genl_request(struct out *o, const struct nlmsghdr *h)
{
    if (h->type == NLMSG_NOOP)
        return;
    if (h->type != GENL_ID_CTRL || h->len < sizeof *h + 4) {
        reply_error(o, h, -ENOENT);     /* (no such family) */
        return;
    }
    uint8_t cmd = *(const uint8_t *)(h + 1);
    if (cmd != CTRL_CMD_GETFAMILY) {
        reply_error(o, h, -EOPNOTSUPP);
        return;
    }
    if ((h->flags & NLM_F_DUMP) == NLM_F_DUMP) {
        ctrl_family(o, NLM_F_MULTI);
        done(o);
        return;
    }
    const uint16_t *id = find_attr(h, 4, CTRL_ATTR_FAMILY_ID, 2);
    const char *name = find_attr(h, 4, CTRL_ATTR_FAMILY_NAME, 0);
    int ours = 0;
    if (name) {
        const struct rtattr *a = (const struct rtattr *)name - 1;
        uint32_t len = a->len - (uint32_t)sizeof *a;
        ours = len >= 6 && memcmp(name, "nlctrl", 6) == 0 && (len == 6 || name[6] == 0);
    } else if (id) {
        const struct rtattr *a = (const struct rtattr *)id - 1;
        ours = a->len >= sizeof *a + 2 && *id == GENL_ID_CTRL;
    } else {
        reply_error(o, h, -EINVAL);
        return;
    }
    if (!ours) {
        reply_error(o, h, -ENOENT);
        return;
    }
    ctrl_family(o, 0);
    if (h->flags & NLM_F_ACK)
        reply_error(o, h, 0);
}

/* RTM_GETROUTE for one destination ("ip route get"; dockerd asks so whether a
   gateway can be reached): the route a packet there would take */
static int route_get(struct out *o, const struct nlmsghdr *h)
{
    if (h->len < sizeof *h + sizeof(struct rtmsg))
        return -EINVAL;
    const struct rtmsg *q = (const void *)(h + 1);
    int six = q->family == AF_INET6_, len = six ? 16 : 4;
    if (!six && q->family != AF_INET)
        return -EOPNOTSUPP;
    const uint8_t *dst = find_attr(h, sizeof *q, RTA_DST, (uint32_t)len);
    const uint32_t *oif = find_attr(h, sizeof *q, RTA_OIF, 4), *mark = find_attr(h, sizeof *q, 16 /* RTA_MARK */, 4);
    if (!dst)
        return -EINVAL;
    int local, dev = LO_INDEX, err = -ENETUNREACH, mtu = 0, advmss = 0, hops_ = 0;
    uint8_t hop[16], src[16];
    uint32_t ip = 0, gw = 0, from = 0, was = net_tx_mark;
    if (!six) {
        memcpy(&ip, dst, 4);
        ip = ntohl(ip);
    }
    local = six ? ip6_is_ours(dst) : net_is_ours(ip);
    if (!local) {
        const uint8_t *from_ = find_attr(h, sizeof *q, 2 /* RTA_SRC */, (uint32_t)len);
        const uint32_t *iif = find_attr(h, sizeof *q, 3 /* RTA_IIF */, 4), *uid = find_attr(h, sizeof *q, 25 /* RTA_UID */, 4);
        const uint8_t *proto = find_attr(h, sizeof *q, 27 /* RTA_IP_PROTO */, 1);
        const uint16_t *sp = find_attr(h, sizeof *q, 28 /* RTA_SPORT */, 2), *dp = find_attr(h, sizeof *q, 29 /* RTA_DPORT */, 2);
        net_fl = (struct net_flow){ .iif = iif ? (int)*iif : 0, .uid = uid ? *uid : current->fsuid, .proto = proto ? *proto : 0,
                                    .tos = q->tos, .sport = sp ? ntohs(*sp) : 0, .dport = dp ? ntohs(*dp) : 0 };
        if (from_)
            memcpy(net_fl.src, from_, (size_t)len);
        net_tx_mark = mark ? *mark : 0;
        struct netdev *d = six ? ip6_route(dst, oif ? (int)*oif : 0, hop, &err) : net_route(ip, &gw);
        net_tx_mark = was;
        net_fl = (struct net_flow){ 0 };
        if (!d && !six)
            err = net_noroute();
        if (!d || (oif && *oif && *oif != (uint32_t)d->index))
            return err;
        dev = d->index;
        mtu = net_route_mtu, advmss = net_route_advmss, hops_ = net_route_hops;
        from = six ? 0 : net_route_src ? net_route_src : ip4_src(d, gw);
        if (gw == ip)
            gw = 0;
    } else {
        from = ip;
    }
    struct rtmsg *r = begin(o, RTM_NEWROUTE, 0, sizeof *r);
    r->family = q->family;
    r->dst_len = (uint8_t)(len * 8);
    r->table = 254;
    r->type = local ? 2 : 1;            /* RTN_LOCAL, RTN_UNICAST */
    r->flags = 0x200;                   /* RTM_F_CLONED */
    attr32(o, RTA_TABLE, 254);
    attr(o, RTA_DST, dst, (uint32_t)len);
    if (!six && gw)
        attr_ip(o, RTA_GATEWAY, gw);
    if (six && !local && !in6_eq(hop, dst))
        attr(o, RTA_GATEWAY, hop, 16);
    attr32(o, RTA_OIF, (uint32_t)dev);
    if (six && ip6_src_for(dst, local ? 0 : dev, src))
        attr(o, RTA_PREFSRC, src, 16);
    else if (!six && from)
        attr_ip(o, RTA_PREFSRC, from);
    metrics_attr(o, mtu, advmss, hops_);
    end(o);
    return 0;
}

/* NETLINK_GET_STRICT_CHK: a dump's header must be the type's own, and what
   it and its attributes name is a filter; what cannot be one is EINVAL.
   (Without it they are not looked at, as Linux: iproute2 filters itself) */
static int dump_filter(struct out *o, const struct nlmsghdr *h)
{
    const uint8_t *b = (const uint8_t *)(h + 1);
    uint32_t body = h->type == RTM_GETLINK ? 16 : h->type == RTM_GETADDR ? 8 : 12, have = h->len - (uint32_t)sizeof *h;
    memset(&o->only, 0, sizeof o->only);
    if (have < body)
        return -EINVAL;
    o->only.type = (uint16_t)(h->type - 2);     /* (RTM_NEW* of RTM_GET*) */
    int bad = 0;
    for (uint32_t i = 1; i < body; i++)         /* (byte 0: the family) */
        switch (h->type) {
        case RTM_GETADDR: bad |= i < 4 && b[i]; break;
        case RTM_GETROUTE: bad |= (i < 4 || i == 6 || i >= 8) && b[i]; break;
        default: bad |= b[i]; break;
        }
    if (bad)
        return -EINVAL;
    if (h->type == RTM_GETADDR)
        memcpy(&o->only.index, b + 4, 4);
    if (h->type == RTM_GETROUTE)
        o->only.table = b[4], o->only.proto = b[5], o->only.rtype = b[7];
    for (uint32_t at = ALIGN4(body); at + sizeof(struct rtattr) <= have;) {
        struct rtattr a;
        int32_t v = 0;
        memcpy(&a, b + at, sizeof a);
        if (a.len < sizeof a || a.len > have - at)
            return -EINVAL;
        if (a.len >= sizeof a + 4)
            memcpy(&v, b + at + sizeof a, 4);
        int t = a.type & 0x3FFF;
        if (h->type == RTM_GETROUTE && t == 15)
            o->only.table = (uint32_t)v;
        else if (h->type == RTM_GETROUTE && t == 4)
            o->only.index = v;
        else if ((h->type == RTM_GETLINK && t == 10) || (h->type == RTM_GETNEIGH && t == 9))
            o->only.master = v;
        else if (h->type == RTM_GETNEIGH && t == 8)     /* NDA_IFINDEX */
            o->only.index = v;
        else if (h->type == RTM_GETLINK && t == 18)
            link_kind(b + at + sizeof a, a.len - (uint32_t)sizeof a, o->only.kind);
        else if (h->type != RTM_GETLINK || t != 29)     /* (IFLA_EXT_MASK: no more to show) */
            return -EINVAL;
        at += ALIGN4(a.len);
    }
    if (((o->only.index && o->only.index != LO_INDEX && !nl_dev(o->only.index)) ||
         (o->only.master && !nl_dev(o->only.master))))
        return h->type == RTM_GETNEIGH || h->type == RTM_GETLINK ? -EINVAL : -ENODEV;
    o->only.on = o->only.kind[0] || o->only.index || o->only.master || o->only.table || o->only.proto || o->only.rtype;
    return 0;
}

long nl_send(struct socket *s, const char *buf, uint64_t n)
{
    if (s->rq_bytes > NL_UNREAD)
        return -ENOBUFS;
    if (s->proto == NETLINK_NETFILTER && nft_on())
        return nft_send(s, buf, n);     /* (the unit NFTABLES; else, below: empty, refusing) */
    struct out *o = kmalloc(sizeof *o);
    if (!o)
        return -ENOMEM;
    o->only.on = 0;
    o->s = s;
    o->len = 0;
    o->pid = s->lip;                    /* the socket's netlink port id */
    uint64_t off = 0;
    while (off + sizeof(struct nlmsghdr) <= n) {
        const struct nlmsghdr *h = (const struct nlmsghdr *)(buf + off);
        if (h->len < sizeof *h || off + h->len > n)
            break;
        o->seq = h->seq;
        if (s->proto == 4 /* NETLINK_SOCK_DIAG */) {
            if (h->flags & NLM_F_REQUEST)
                diag_request(o, h);
        } else if (s->proto == NETLINK_GENERIC) {
            if (h->flags & NLM_F_REQUEST)
                genl_request(o, h);
        } else if (s->proto == NETLINK_NETFILTER) {
            if (h->flags & NLM_F_REQUEST)
                nfnl_request(o, h);
        } else if (h->flags & NLM_F_REQUEST) {
            uint8_t family = h->len > sizeof *h ? *(const uint8_t *)(h + 1) : 0;
            switch (h->type) {
            case RTM_GETLINK:
            case RTM_GETADDR:
            case RTM_GETROUTE:
            case RTM_GETNEIGH:
            case RTM_GETRULE:
                if (h->flags & NLM_F_DUMP) {
                    int e = s->nl_strict ? dump_filter(o, h) : 0;
                    if (e < 0) {        /* (a dump's error comes in its end, as Linux's) */
                        int32_t *v = begin(o, NLMSG_DONE, NLM_F_MULTI, 4);
                        *v = -errno_out(-e);
                        end(o);
                    } else
                        dump(o, h->type, family);
                    o->only.on = 0;
                } else if (h->type == RTM_GETLINK && h->len >= sizeof *h + sizeof(struct ifinfomsg)) {
                    int index = ((const struct ifinfomsg *)(h + 1))->index;
                    char name[16];
                    int got = ifname_attr(h, sizeof(struct ifinfomsg), name);
                    if (got < 0)
                        index = 0;
                    else if (got && strcmp(name, "lo") == 0)
                        index = LO_INDEX;
                    else if (got)
                        index = nl_dev_name(name) ? nl_dev_name(name)->index : 0;
                    if (index == LO_INDEX || nl_dev(index))
                        link_msg(o, index, 0);
                    else
                        reply_error(o, h, -ENODEV);
                } else if (h->type == RTM_GETROUTE) {
                    int e = route_get(o, h);
                    if (e < 0)
                        reply_error(o, h, e);
                } else {
                    reply_error(o, h, -EOPNOTSUPP);
                }
                break;
            case RTM_GETQDISC:
                if (h->flags & NLM_F_DUMP) {
                    qdisc_msg(o, LO_INDEX);
                    for (int i = 0; i < NETDEV_MAX; i++)
                        if (nl_used(i))
                            qdisc_msg(o, netdevs[i].index);
                    done(o);
                } else {
                    reply_error(o, h, -EOPNOTSUPP);
                }
                break;
            case RTM_GETNEXTHOP: {
                int e = nh_get(o, h);
                if (e < 0)
                    reply_error(o, h, e);
                break;
            }
            case 42:                    /* RTM_GETTCLASS */
            case 46:                    /* RTM_GETTFILTER */
            case 66:                    /* RTM_GETNEIGHTBL */
            case 74:                    /* RTM_GETADDRLABEL */
            case 82:                    /* RTM_GETNETCONF */
                if (h->flags & NLM_F_DUMP)
                    done(o);            /* none to show */
                else
                    reply_error(o, h, -EOPNOTSUPP);
                break;
            case 90:                    /* RTM_GETNSID: no namespace has an id here */
                if (h->flags & NLM_F_DUMP) {
                    done(o);
                } else {
                    begin(o, 88, 0, 4);  /* RTM_NEWNSID, rtgenmsg */
                    attr32(o, 1, 0xFFFFFFFFu);  /* NETNSA_NSID: NETNSA_NSID_NOT_ASSIGNED */
                    end(o);
                }
                break;
            case NLMSG_NOOP:
                break;
            default: {
                /* what goes is told as it was, before; what comes, after */
                int index = 0;
                struct out *gone = 0;
                if ((h->type == RTM_NEWLINK || h->type == RTM_SETLINK) && h->len >= sizeof *h + 8)
                    index = ((const struct ifinfomsg *)(h + 1))->index;
                if (h->type == RTM_DELLINK && h->len >= sizeof *h + 8 &&
                    nl_dev(((const struct ifinfomsg *)(h + 1))->index) &&
                    nl_dev(((const struct ifinfomsg *)(h + 1))->index)->bridge) {
                    gone = notice(GRP_LINK);
                    if (gone)
                        link_msg(gone, ((const struct ifinfomsg *)(h + 1))->index, 0);
                }
                int err = change(h);
                if (err || (h->flags & NLM_F_ACK))
                    reply_error(o, h, err);
                if (err) {
                    kfree(gone);
                } else if (h->type == RTM_DELLINK) {
                    notice_send(gone, h->type);
                } else if (h->type == RTM_NEWROUTE || h->type == RTM_DELROUTE) {
                    notice_route(h, h->type);
                } else if ((h->type == RTM_NEWLINK || h->type == RTM_SETLINK) &&
                           ((index = index ? index : name_index(h)) == LO_INDEX || nl_dev(index))) {
                    struct out *n = notice(GRP_LINK);
                    if (n)
                        link_msg(n, index, 0);
                    notice_send(n, RTM_NEWLINK);
                }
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

#define SIOCGIFNAME   0x8910
#define SIOCGIFCONF   0x8912
#define SIOCGIFFLAGS  0x8913
#define SIOCSIFFLAGS  0x8914
#define SIOCGIFADDR   0x8915
#define SIOCGIFBRDADDR 0x8919
#define SIOCSIFBRDADDR 0x891A
#define SIOCGIFNETMASK 0x891B
#define SIOCSIFNETMASK 0x891C
#define SIOCGIFMETRIC 0x891D
#define SIOCGIFMTU    0x8921
#define SIOCSIFMTU    0x8922
#define SIOCSIFNAME   0x8923
#define SIOCSIFHWADDR 0x8924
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
        uint8_t raw[UWORD == 4 ? 16 : 24];      /* (struct ifmap has two longs) */
    } u;
};

static int if_index(const char *name);

/* struct rtentry */
struct rtentry_k {
    uint8_t pad1[UWORD];
    struct sockaddr_in_k dst, gateway, genmask;
    uint16_t flags, pad2;
    uint8_t pad3[UWORD == 8 ? 20 : 8];  /* (to a word, a long and a pointer) */
    uint8_t metric[UWORD], dev[UWORD], mtu[UWORD], window[UWORD], irtt[UWORD];
};
#define RTF_GATEWAY 0x0002
#define RTF_HOST    0x0004
#define RTF_MTU     0x0040
#define RTF_WINDOW  0x0080
#define RTF_IRTT    0x0100
#define RTF_REJECT  0x0200

/* a route request made here, as a program's netlink one */
struct route_req {
    struct nlmsghdr h;
    struct rtmsg r;
    uint32_t room[32];
};

static void req_attr(struct route_req *q, uint16_t type, const void *v, uint32_t n)
{
    struct rtattr *a = (struct rtattr *)((uint8_t *)q + q->h.len);
    a->len = (uint16_t)(sizeof *a + n);
    a->type = type;
    memcpy(a + 1, v, n);
    q->h.len += ALIGN4(a->len);
}

static long route_req_do(struct route_req *q)
{
    int e = change(&q->h);
    if (!e)
        notice_route(&q->h, q->h.type);
    return e;
}

static void route_req_init(struct route_req *q, uint64_t req, int family)
{
    memset(q, 0, sizeof *q);
    q->h.len = sizeof q->h + sizeof q->r;
    q->h.type = req == SIOCADDRT ? RTM_NEWROUTE : RTM_DELROUTE;
    q->h.flags = req == SIOCADDRT ? 0x600 : 0;      /* NLM_F_CREATE | NLM_F_EXCL */
    q->r.family = (uint8_t)family;
    q->r.type = RTN_UNICAST;
    q->r.protocol = 3;                              /* RTPROT_BOOT */
}

/* SIOCADDRT, SIOCDELRT (route add, route del; busybox's too): as netlink's,
   read as Linux's rtentry_to_fib_config. Only a default route was done;
   any other was said to be, and was not */
static long route_ioctl(uint64_t req, unsigned long arg)
{
    struct rtentry_k rt;
    struct route_req q;
    if (!capable(CAP_NET_ADMIN))
        return -EPERM;
    if (copy_from_user(&rt, arg, sizeof rt))
        return -EFAULT;
    if (rt.dst.family != AF_INET)
        return -EAFNOSUPPORT;
    uint32_t mask = 0xFFFFFFFFu, dst = ntohl(rt.dst.addr);
    if (!(rt.flags & RTF_HOST)) {
        mask = ntohl(rt.genmask.addr);
        if (rt.genmask.family != AF_INET && (mask || rt.genmask.family))
            return -EAFNOSUPPORT;
        if ((~mask & (~mask + 1)) || (dst & ~mask))
            return -EINVAL;             /* (a mask with holes, or bits past it) */
    }
    route_req_init(&q, req, AF_INET);
    q.r.dst_len = (uint8_t)ip4_plen(mask);
    if (q.r.dst_len)
        req_attr(&q, RTA_DST, &rt.dst.addr, 4);
    int16_t metric;
    memcpy(&metric, rt.metric, 2);
    if (metric) {
        uint32_t m = (uint32_t)(metric - 1);
        req_attr(&q, RTA_PRIORITY, &m, 4);
    }
    if (rt.flags & RTF_REJECT) {
        q.r.type = RTN_UNREACHABLE;
        q.r.scope = 254;
        return route_req_do(&q);
    }
    if (get_word(rt.dev)) {
        char name[16];
        long n = strncpy_from_user(name, get_word(rt.dev), sizeof name);
        if (n < 0)
            return n;
        name[15] = 0;
        for (int i = 0; name[i]; i++)
            if (name[i] == ':')
                name[i] = 0;            /* (an alias: its interface) */
        uint32_t oif = (uint32_t)if_index(name);
        if (!oif)
            return -ENODEV;
        req_attr(&q, RTA_OIF, &oif, 4);
    }
    int gw = rt.gateway.family == AF_INET && rt.gateway.addr;
    if (gw)
        req_attr(&q, RTA_GATEWAY, &rt.gateway.addr, 4);
    if (req == SIOCADDRT) {
        if ((rt.flags & RTF_GATEWAY) && !gw)
            return -EINVAL;
        if (rt.flags & (RTF_WINDOW | RTF_IRTT))
            return -EOPNOTSUPP;
        if (rt.flags & RTF_MTU) {
            struct rtattr m[2] = { { 0, 0 }, { 0, 0 } };
            uint32_t v = (uint32_t)get_word(rt.mtu);
            m[0].len = 8;
            m[0].type = RTAX_MTU;
            memcpy(&m[1], &v, 4);
            req_attr(&q, RTA_METRICS, m, 8);
        }
        q.r.scope = gw && (rt.flags & RTF_GATEWAY) ? 0 : 253;       /* (universe, link) */
    }
    return route_req_do(&q);
}

/* the same of an AF_INET6 socket: struct in6_rtmsg */
static long route_ioctl6(uint64_t req, unsigned long arg)
{
    struct {
        uint8_t dst[16], src[16], gw[16];
        uint32_t type;
        uint16_t dst_len, src_len;
        uint32_t metric;
        uint8_t info[UWORD == 8 ? 12 : 4];      /* (to a word, a long) */
        uint32_t flags;
        int32_t index;
    } rt;
    struct route_req q;
    if (!capable(CAP_NET_ADMIN))
        return -EPERM;
    if (copy_from_user(&rt, arg, sizeof rt))
        return -EFAULT;
    if (rt.dst_len > 128 || rt.src_len > 128)
        return -EINVAL;
    if (rt.src_len)
        return -EOPNOTSUPP;
    route_req_init(&q, req, AF_INET6_);
    q.r.dst_len = (uint8_t)rt.dst_len;
    if (rt.dst_len)
        req_attr(&q, RTA_DST, rt.dst, 16);
    if (rt.metric)
        req_attr(&q, RTA_PRIORITY, &rt.metric, 4);
    if (rt.index)
        req_attr(&q, RTA_OIF, &rt.index, 4);
    if (rt.flags & RTF_GATEWAY)
        req_attr(&q, RTA_GATEWAY, rt.gw, 16);
    if (rt.flags & RTF_REJECT)
        q.r.type = RTN_UNREACHABLE;
    return route_req_do(&q);
}

static int if_index(const char *name)
{
    if (strcmp(name, "lo") == 0)
        return LO_INDEX;
    struct netdev *d = nl_dev_name(name);
    return d ? d->index : 0;
}

static void put_in(struct sockaddr_in_k *sa, uint32_t ip)
{
    memset(sa, 0, sizeof *sa);
    sa->family = AF_INET;
    sa->addr = htonl(ip);
}

/* SIOCSIFADDR, SIOCSIFNETMASK, SIOCSIFBRDADDR with v on interface idx's
   address old (0: it has none of that label), as Linux: a new address has
   its class's mask, and takes the old one's place; 0.0.0.0 leaves none */
static int ioctl_addr4(int idx, struct ip4a *old, uint64_t req, uint32_t v, const char *label)
{
    struct netdev *d = nl_dev(idx);
    struct ip4a a;
    memset(&a, 0, sizeof a);
    if (req != SIOCSIFADDR) {
        if (!old)
            return -EADDRNOTAVAIL;
        if (req == SIOCSIFBRDADDR) {
            old->bcast = v;
            return 0;
        }
        if (~v & (~v + 1))
            return -EINVAL;             /* (a mask with holes) */
        if (old->mask == v)
            return 0;
        a = *old;
        a.mask = v;
        if (a.bcast == (old->ip | ~old->mask))
            a.bcast = v < 0xFFFFFFFEu ? a.ip | ~v : 0;
    } else {
        if (v >> 28 == 14 || v >> 28 == 15)
            return -EINVAL;
        if (old && old->ip == v)
            return 0;
        a.ip = a.peer = v;
        a.mask = d && d->l3 ? 0xFFFFFFFFu : v >> 31 == 0 ? 0xFF000000u : v >> 30 == 2 ? 0xFFFF0000u : 0xFFFFFF00u;
        if (d && !d->l3)
            a.bcast = v | ~a.mask;
        if (!d)
            a.scope = 254;
        memcpy(a.label, label, strlen(label) + 1);
    }
    if (old)
        ip4_del(idx, old);
    return a.ip ? ip4_add(idx, &a, 1, 0) : 0;
}

/* an IPv6 address to or from an interface (ifconfig NAME add ADDR/LEN); they were
   read as a struct ifreq, the address's bytes as the name */
long net_ioctl6(uint64_t req, unsigned long arg)
{
    if (req == SIOCADDRT || req == SIOCDELRT)
        return route_ioctl6(req, arg);
    struct { uint8_t a[16]; uint32_t plen; int32_t index; } r;
    if (!capable(CAP_NET_ADMIN))
        return -EPERM;
    if (copy_from_user(&r, arg, sizeof r))
        return -EFAULT;
    if (r.plen > 128)
        return -EINVAL;
    if (r.index == LO_INDEX)
        return req == SIOCSIFADDR && in6_eq(r.a, in6_loopback) ? -EEXIST : -EOPNOTSUPP;
    if (!nl_dev(r.index))
        return -ENODEV;
    if (req == SIOCDIFADDR)
        return ip6_addr_del(r.index, r.a, (int)r.plen);
    return ip6_addr_on(r.index, r.a) ? -EEXIST : ip6_addr_add(r.index, r.a, (int)r.plen, 0x80, 0xFFFFFFFFu, 0xFFFFFFFFu);
}

long net_ioctl(uint64_t req, unsigned long arg)
{
    if (req == SIOCGIFCONF) {
        struct { int32_t len; uint64_t buf; } c;
        uint8_t w[2 * UWORD];           /* (an int, aligned as the pointer after it) */
        if (copy_from_user(w, arg, sizeof w))
            return -EFAULT;
        memcpy(&c.len, w, 4);
        c.buf = get_word(w + UWORD);
        int n = LO_ADDR ? 1 : 0;
        for (int i = 0; i < NETDEV_MAX; i++)
            for (const struct ip4a *a = nl_used(i) ? netdevs[i].a4 : 0; a; a = a->next)
                n++;
        for (const struct ip4a *a = net_nif()->lo4; a; a = a->next)
            n++;
        if (!c.buf) {
            c.len = n * (int32_t)sizeof(struct ifreq_k);
            return put_user(c.len, arg);
        }
        int fit = c.len / (int)sizeof(struct ifreq_k);
        if (fit > n)
            fit = n;
        if (fit < 0)
            return -EFAULT;             /* (as the range check of a negative length was) */
        struct ifreq_k *r = kzalloc(((uint64_t)fit + 1) * sizeof *r);   /* (made here, copied out whole) */
        if (!r)
            return -ENOMEM;
        int k = 0;                      /* the interfaces with an address */
        if (LO_ADDR && k < fit) {
            memcpy(r[k].name, "lo", 3);
            put_in(&r[k].u.addr, IP4(127, 0, 0, 1));
            k++;
        }
        for (int i = -1; i < NETDEV_MAX; i++) {
            const char *name = i < 0 ? "lo" : netdevs[i].name;
            for (const struct ip4a *a = i < 0 ? net_nif()->lo4 : nl_used(i) ? netdevs[i].a4 : 0; a && k < fit; a = a->next) {
                memcpy(r[k].name, a->label[0] ? a->label : name, strlen(a->label[0] ? a->label : name) + 1);
                put_in(&r[k].u.addr, a->ip);
                k++;
            }
        }
        int bad = copy_to_user(c.buf, r, (uint64_t)fit * sizeof r[0]) != 0;
        kfree(r);
        if (bad)
            return -EFAULT;
        c.len = fit * (int32_t)sizeof(struct ifreq_k);
        return put_user(c.len, arg);
    }
    if (req == SIOCADDRT || req == SIOCDELRT) {
        return route_ioctl(req, arg);
    }
    if (req == 0x89a0 || req == 0x89a1) {   /* SIOCBRADDBR, SIOCBRDELBR: brctl addbr/delbr NAME */
        char name[16];
        long n = strncpy_from_user(name, arg, sizeof name);
        if (n < 0)
            return n;
        if (n >= (long)sizeof name)
            return -EINVAL;
        if (!capable(CAP_NET_ADMIN))
            return -EPERM;
        if (req == 0x89a0)
            return br_add(name, 0);
        struct netdev *b = nl_dev_name(name);
        if (!b)
            return -ENXIO;
        if (!b->bridge)
            return -EPERM;
        if (b->up)
            return -EBUSY;              /* (as Linux: down first) */
        return br_del(b);
    }
    /* the request copied in; a query's answer copied out whole at the end */
    struct ifreq_k r;
    if (copy_from_user(&r, arg, sizeof r))
        return -EFAULT;
    if (req == SIOCGIFNAME) {
        int idx = r.u.ivalue;
        struct netdev *nd = nl_dev(idx);
        if (idx != LO_INDEX && !nd)
            return -ENODEV;
        const char *nm = idx == LO_INDEX ? "lo" : nd->name;
        memcpy(r.name, nm, strlen(nm) + 1);
        return copy_to_user(arg, &r, sizeof r);
    }
    /* NAME:x is the address of that label (ifconfig eth0:1); the rest is
       asked of the interface */
    r.name[15] = 0;
    char base[16];
    memcpy(base, r.name, sizeof base);
    int alias = 0;
    for (int i = 0; base[i]; i++)
        if (base[i] == ':')
            alias = 1, base[i] = 0;
    int idx = if_index(base);
    if (!idx)
        return -ENODEV;
    int lo = idx == LO_INDEX;
    struct netdev *d = lo ? 0 : nl_dev(idx);
    struct ip4a *a4 = *ip4_list(idx);
    while (a4 && strcmp(a4->label, alias ? r.name : "") != 0)
        a4 = a4->next;
    const struct ip4a *q = lo && !alias ? (LO_ADDR ? &lo_a4 : a4) : a4;
    switch (req) {
    case 0x89a2:                        /* SIOCBRADDIF, SIOCBRDELIF: brctl addif/delif BR PORT (ifr_ifindex) */
    case 0x89a3: {
        if (!capable(CAP_NET_ADMIN))
            return -EPERM;
        struct netdev *p = nl_dev(r.u.ivalue);
        if (lo || !d->bridge)
            return -EOPNOTSUPP;
        if (!p)
            return -ENODEV;
        if (req == 0x89a2)
            return br_enslave(d, p);
        return p->master == d->index ? br_release(p) : -EINVAL;
    }
    case SIOCSIFNAME: {
        if (!capable(CAP_NET_ADMIN))
            return -EPERM;
        char want[16];
        memcpy(want, r.u.raw, 15);      /* ifr_newname */
        want[15] = 0;
        return rename_dev(idx, want);
    }
    case SIOCGIFFLAGS:
        r.u.flags = (int16_t)(lo ? IFF_LOOPBACK | (LO_UP ? IFF_UP | IFF_RUNNING : 0)
                                 : DEV_IFF(d) | (d->up ? IFF_UP : 0) |
                                   (d->up && !d->nocarrier ? IFF_RUNNING : 0));
        break;
    case SIOCGIFADDR:
    case SIOCGIFNETMASK:
    case SIOCGIFBRDADDR:
        if (!q)
            return -EADDRNOTAVAIL;
        put_in(&r.u.addr, req == SIOCGIFADDR ? q->ip : req == SIOCGIFNETMASK ? q->mask : q->bcast);
        break;
    case SIOCGIFMTU:     r.u.ivalue = lo ? 65536 : NETDEV_MTU(d); break;
    case SIOCSIFMTU:
        if (!capable(CAP_NET_ADMIN))
            return -EPERM;
        return set_mtu(idx, r.u.ivalue);
    case SIOCGIFINDEX:   r.u.ivalue = idx; break;
    case SIOCGIFMETRIC:  r.u.ivalue = 0; break;
    case SIOCGIFTXQLEN:  r.u.ivalue = 1000; break;
    case SIOCGIFMAP:     memset(r.u.raw, 0, sizeof r.u.raw); break;
    case SIOCSIFHWADDR:
        if (!capable(CAP_NET_ADMIN))
            return -EPERM;
        if (!lo && !d->l3 && r.u.hw.family != ARPHRD_ETHER)
            return -EINVAL;
        return set_mac(idx, r.u.hw.data);
    case SIOCGIFHWADDR:
        memset(&r.u.hw, 0, sizeof r.u.hw);
        r.u.hw.family = lo ? ARPHRD_LOOPBACK : d->l3 ? ARPHRD_NONE : ARPHRD_ETHER;
        if (!lo && !d->l3)
            memcpy(r.u.hw.data, d->mac, 6);
        break;
    case SIOCSIFFLAGS:
    case SIOCSIFADDR:
    case SIOCSIFNETMASK:
    case SIOCSIFBRDADDR:
        if (!capable(CAP_NET_ADMIN))
            return -EPERM;
        if (req == SIOCSIFFLAGS && alias) {     /* down: that address goes */
            if (!a4)
                return -EADDRNOTAVAIL;
            if (!(r.u.flags & IFF_UP))
                ip4_del(idx, a4);
            return 0;
        }
        if (lo && !alias) {
            if (req == SIOCSIFFLAGS)
                lo_set_up(r.u.flags & IFF_UP);
            else if (req == SIOCSIFADDR)
                LO_ADDR = ntohl(r.u.addr.addr) == IP4(127, 0, 0, 1);
            return 0;
        }
        if (req == SIOCSIFFLAGS) {
            if ((r.u.flags & IFF_UP) && lower_down(d))
                return -ENETDOWN;
            netdev_set_up(d, r.u.flags & IFF_UP);
        } else {
            return ioctl_addr4(idx, a4, req, ntohl(r.u.addr.addr), alias ? r.name : "");
        }
        return 0;
    default:
        return req == 0x8946 ? -EOPNOTSUPP : -ENOTTY;   /* (SIOCETHTOOL: no ethtool operations; tcpdump goes on after that) */
    }
    return copy_to_user(arg, &r, sizeof r);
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
                         "    lo: %7llu %7llu    0    0    0     0          0         0 "
                         "%8llu %7llu    0    0    0     0       0          0\n", net_nif()->lo_bytes, net_nif()->lo_packets,
                         net_nif()->lo_bytes, net_nif()->lo_packets);
    for (int i = 0; i < NETDEV_MAX && len < (long)n; i++) {
        struct netdev *d = &netdevs[i];
        if (!nl_used(i))
            continue;
        if (d->used)
            len += ksnprintf(buf + len, n - (size_t)len,
                             "%6s: %7llu %7llu    0 %4llu    0     0          0         0 "
                             "%8llu %7llu    0 %4llu    0     0       0          0\n",
                             d->name, d->rx_bytes, d->rx_packets, d->rx_dropped,
                             d->tx_bytes, d->tx_packets, d->tx_dropped);
    }
    return len < (long)n ? len : (long)n;
}

/* /proc/net/arp: the ARP cache, as Linux prints it (busybox's arp reads it) */
long net_proc_arp(char *buf, size_t n)
{
    long len = ksnprintf(buf, n, "IP address       HW type     Flags       HW address            Mask     Device\n");
    int index, known;
    uint32_t ip;
    uint8_t m[6];
    for (int i = 0, r; (r = arp_entry(i, &index, &ip, m, &known)) >= 0 && len < (long)n; i++) {
        struct netdev *d = r ? nl_dev(index) : 0;
        if (!d)
            continue;
        char a[16];
        ksnprintf(a, sizeof a, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
        len += ksnprintf(buf + len, n - (size_t)len, "%-16s 0x1         0x%x         %02x:%02x:%02x:%02x:%02x:%02x     *        %s\n",
                         a, known == 3 ? 6 : 2, m[0], m[1], m[2], m[3], m[4], m[5], d->name);
    }
    return len < (long)n ? len : (long)n;
}

long net_proc_route(char *buf, size_t n)
{
    long len = ksnprintf(buf, n, "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\t"
                                 "Mask\t\tMTU\tWindow\tIRTT\n");
    /* addresses in network order, printed as the host's %08X of it */
    struct netdev *g = nl_dev(net_nif()->gw_index);
    if (g && g->up && net_nif()->gw && len < (long)n)
        len += ksnprintf(buf + len, n - (size_t)len,
                         "%s\t00000000\t%08X\t0003\t0\t0\t0\t00000000\t0\t0\t0\n", g->name, htonl(net_nif()->gw));
    for (int i = 0; i < NETDEV_MAX && len < (long)n; i++) {
        struct netdev *d = &netdevs[i];
        if (!nl_used(i))
            continue;
        for (const struct ip4a *a = d->up ? d->a4 : 0; a && len < (long)n; a = a->next)
            if (ip4_routed(a))
                len += ksnprintf(buf + len, n - (size_t)len,
                                 "%s\t%08X\t00000000\t0001\t0\t0\t%u\t%08X\t0\t0\t0\n",
                                 d->name, htonl(a->peer & a->mask), a->metric, htonl(a->mask));
    }
    /* main's routes of the tables (networkd's default route is one: a program
       that looks for the default interface here found none) */
    for (int i = 0; i < 256 && len < (long)n; i++) {
        const struct fib_route *f = fib_route_at(i);
        if (!f || f->table != 254 || f->type == RTN_THROW)
            continue;
        struct netdev *d = f->type == RTN_UNICAST ? nl_dev(f->oif) : 0;
        if (f->type == RTN_UNICAST && (!d || !d->up))
            continue;
        len += ksnprintf(buf + len, n - (size_t)len, "%s\t%08X\t%08X\t%04X\t0\t0\t%u\t%08X\t%d\t0\t0\n",
                         d ? d->name : "*", htonl(f->dst), htonl(f->gw),
                         1 | (f->gw ? RTF_GATEWAY : 0) | (f->plen == 32 ? RTF_HOST : 0) |
                             (f->type == RTN_UNREACHABLE || f->type == RTN_PROHIBIT ? RTF_REJECT : 0),
                         f->metric, htonl(ip4_mask(f->plen)), f->advmss ? f->advmss + 40 : 0);
    }
    return len < (long)n ? len : (long)n;
}

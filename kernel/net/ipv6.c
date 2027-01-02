/* Rainyday: IPv6 (ticket 0165). Beside IPv4, not on top of it: its own
   addresses, neighbour discovery for ARP, ICMPv6, SLAAC and a route table.

   Addresses: per interface, a link-local one from its MAC (EUI-64) once it
   is up (not on a TUN: no link layer, as Linux's), ::1 on lo when lo is up,
   static ones (ip -6 addr add) and SLAAC's from a router's prefix.
   Duplicate address detection on an Ethernet link (one solicitation, a
   second's wait; accept_dad=0 or IFA_F_NODAD: none).

   Routes: every address's prefix is on its link; the table (ip -6 route)
   adds routes by gateway or device, and a router's advertisement a
   default route for its lifetime. Longest prefix, then the lowest metric.

   Received: from the wire (net_rx, net_rx_l3) and from ourselves (the loop
   queue, as IPv4's). Extension headers are skipped (hop-by-hop, routing,
   destination options); fragments to us are reassembled first (net/frag.c),
   and what is bigger than the path's MTU goes out in fragments (not TCP).
   The packet filter (nft_hook6) runs on every whole packet.

   Runs under the big lock, as the rest of the stack. An address, and a
   neighbour, is its interface's network namespace's; a route and a path's
   MTU have theirs in them. */
#include <stdint.h>
#include "net.h"
#include "socket.h"
#include "nft.h"
#include "../proc.h"
#include "../kprintf.h"
#include "../errno.h"
#include "../lib/string.h"
#include "../ns.h"
#include "../kmalloc.h"
#include "../random.h"

const uint8_t in6_any[16];
const uint8_t in6_loopback[16] = { [15] = 1 };

int in6_eq(const uint8_t *a, const uint8_t *b) { return memcmp(a, b, 16) == 0; }
int in6_is_any(const uint8_t *a) { return in6_eq(a, in6_any); }
int in6_is_ll(const uint8_t *a) { return a[0] == 0xFE && (a[1] & 0xC0) == 0x80; }
int in6_is_mc(const uint8_t *a) { return a[0] == 0xFF; }
int in6_is_v4mapped(const uint8_t *a)
{
    static const uint8_t pre[12] = { [10] = 0xFF, [11] = 0xFF };
    return memcmp(a, pre, 12) == 0;
}
/* a multicast address's scope: 1 interface, 2 link, ... */
static int mc_scope(const uint8_t *a) { return a[1] & 15; }

/* ---- addresses ---- */

#define A6_MAX 32
static struct a6 {
    uint8_t used, plen, flags, scope;
    int index;
    uint8_t a[16];
    uint64_t valid, pref;               /* in ticks; 0: forever */
    uint64_t tentative;                 /* DAD: not ours until then (ticks; 0: done) */
    uint8_t dadfailed;                  /* another host has it: never used */
} addrs[A6_MAX];

/* usable: past duplicate address detection, and it did not fail */
static int usable(const struct a6 *x)
{
    if (x->dadfailed)
        return 0;
    return !x->tentative || ticks >= x->tentative;      /* (ip6_timer ends it, and tells) */
}
static int ll_done[NETDEV_MAX];         /* the interface's link-local made (and RS sent) */
static int rs_left[NETDEV_MAX];
static uint64_t rs_next[NETDEV_MAX];

static int scope_of(const uint8_t *a)
{
    if (in6_eq(a, in6_loopback))
        return 254;                     /* host */
    if (in6_is_ll(a))
        return 253;                     /* link */
    if (a[0] == 0xFE && (a[1] & 0xC0) == 0xC0)
        return 200;                     /* site (fec0::/10, QEMU's slirp) */
    return 0;                           /* universe */
}

static struct netdev *dev_of(int index)
{
    struct netdev *d = netdev_by_index(index);
    return d && d->used ? d : 0;
}

int ip6_addr_at(int i, struct ip6_addr_info *out)
{
    if (i < 0 || i >= A6_MAX)
        return -1;
    if (!addrs[i].used)
        return 0;
    out->index = addrs[i].index;
    memcpy(out->a, addrs[i].a, 16);
    out->plen = addrs[i].plen;
    out->flags = (uint8_t)(addrs[i].flags | (addrs[i].dadfailed ? 0x08 : !usable(&addrs[i]) ? 0x40 : 0));  /* DADFAILED, TENTATIVE */
    out->scope = addrs[i].scope;
    out->valid = addrs[i].valid ? (uint32_t)((addrs[i].valid - ticks) / HZ) : 0xFFFFFFFFu;
    out->pref = addrs[i].pref ? (addrs[i].pref > ticks ? (uint32_t)((addrs[i].pref - ticks) / HZ) : 0) : 0xFFFFFFFFu;
    return 1;
}

/* on interface index, or (-1) any of the namespace at hand */
static struct a6 *addr_find(int index, const uint8_t *a)
{
    for (int i = 0; i < A6_MAX; i++)
        if (addrs[i].used && (index < 0 ? dev_of(addrs[i].index) != 0 : addrs[i].index == index) &&
            in6_eq(addrs[i].a, a))
            return &addrs[i];
    return 0;
}

int ip6_addr_on(int index, const uint8_t *a)
{
    return addr_find(index, a) != 0;
}

static void dad_send(struct netdev *d, const uint8_t *a);

/* what x is now, or that it goes, told to rtnetlink's listeners */
static void tell(const struct a6 *x, int gone)
{
    struct ip6_addr_info o;
    if (ip6_addr_at((int)(x - addrs), &o) == 1)
        nl_addr6_notice(&o, gone);
}

int ip6_addr_add(int index, const uint8_t *a, int plen, int flags, uint32_t valid, uint32_t pref)
{
    if (plen < 0 || plen > 128 || in6_is_mc(a) || in6_is_any(a) || in6_eq(a, in6_loopback) || !dev_of(index))
        return -EINVAL;
    if (dev_of(index)->conf[NC_DISABLE6])
        return -EACCES;
    struct a6 *x = addr_find(index, a);
    int fresh = !x;
    if (!x) {
        for (int i = 0; i < A6_MAX && !x; i++)
            if (!addrs[i].used)
                x = &addrs[i];
        if (!x)
            return -ENOSPC;
        memset(x, 0, sizeof *x);
        x->used = 1;
        x->index = index;
        memcpy(x->a, a, 16);
    }
    x->plen = (uint8_t)plen;
    x->flags = (uint8_t)flags;
    x->scope = (uint8_t)scope_of(a);
    struct netdev *dd = dev_of(index);
    if (fresh && dd && !dd->l3 && !dd->noarp && !(flags & 0x02) && dd->conf[NC_ACCEPT_DAD]) {    /* new on an Ethernet link: DAD (IFA_F_NODAD: none) */
        x->tentative = ticks + HZ;      /* (one solicitation, a second's wait: Linux's defaults) */
        dad_send(dd, a);
    }
    x->valid = valid == 0xFFFFFFFFu ? 0 : ticks + (uint64_t)valid * HZ;
    x->pref = pref == 0xFFFFFFFFu ? 0 : ticks + (uint64_t)pref * HZ;
    tell(x, 0);
    return 0;
}

int ip6_addr_del(int index, const uint8_t *a, int plen)
{
    struct a6 *x = addr_find(index, a);
    if (!x || (plen >= 0 && x->plen != plen))
        return -EADDRNOTAVAIL;
    tell(x, 1);
    x->used = 0;
    return 0;
}

/* the address is this host's: ::1 (lo up), or an up interface's */
int ip6_is_ours(const uint8_t *a)
{
    if (in6_eq(a, in6_loopback))
        return loopback_ok();
    struct a6 *x = addr_find(-1, a);
    struct netdev *d = x ? dev_of(x->index) : 0;
    return d && d->up && usable(x);
}

/* ---- routes ---- */

#define R6_MAX 64
static struct r6 {
    uint8_t used, plen, type, protocol;
    int index;
    uint8_t dst[16], gw[16];
    uint32_t metric, table, nh_id;
    uint8_t hops;
    uint16_t mtu, advmss;
    uint8_t src[16];
    uint64_t until;                     /* 0: forever */
    struct ns *net;
} routes[R6_MAX];

static int prefix_match(const uint8_t *a, const uint8_t *p, int plen)
{
    int full = plen / 8, rest = plen % 8;
    if (memcmp(a, p, (size_t)full))
        return 0;
    if (!rest)
        return 1;
    uint8_t m = (uint8_t)(0xFF << (8 - rest));
    return (a[full] & m) == (p[full] & m);
}

static int dev_ok(struct netdev *d) { return d && d->up && !d->nocarrier; }

/* a table's best route to dst: its prefix length (-1: none), the route (0:
   an address's own prefix, main's) and its interface (0: not unicast) */
static int table6_lookup(uint32_t table, const uint8_t *dst, int oif, struct r6 **rr, struct netdev **dd)
{
    int best = -1;
    uint32_t best_metric = 0;
    *rr = 0;
    *dd = 0;
    if (table == 254)
        for (int i = 0; i < A6_MAX; i++) {      /* the addresses' prefixes: on link (metric 256) */
            struct a6 *x = &addrs[i];
            struct netdev *d = x->used ? dev_of(x->index) : 0;
            if (!d || !dev_ok(d) || x->plen == 128 || x->scope == 253 || (oif && d->index != oif))
                continue;
            if (prefix_match(dst, x->a, x->plen) && (x->plen > best || (x->plen == best && 256 < best_metric)))
                best = x->plen, best_metric = 256, *dd = d, *rr = 0;
        }
    for (int i = 0; i < R6_MAX; i++) {
        struct r6 *r = &routes[i];
        if (!r->used || r->net != net_now() || r->table != table || !prefix_match(dst, r->dst, r->plen))
            continue;
        struct netdev *d = r->type == RTN_UNICAST ? dev_of(r->index) : 0;
        if (r->type == RTN_UNICAST && (!dev_ok(d) || (oif && d->index != oif)))
            continue;
        if (r->plen > best || (r->plen == best && r->metric < best_metric))
            best = r->plen, best_metric = r->metric, *dd = d, *rr = r;
    }
    return best;
}

/* the interface a packet to dst goes out of, and its next hop; 0: none.
   oif: the one asked for (a link-local's scope, SO_BINDTODEVICE), or 0 */
static uint8_t route_src[16];           /* the source the last ip6_route's route names, or 0 */

struct netdev *ip6_route(const uint8_t *dst, int oif, uint8_t *hop, int *err)
{
    memset(route_src, 0, 16);
    net_route_mtu = net_route_advmss = net_route_hops = 0;
    *err = -ENETUNREACH;
    if (in6_is_ll(dst) || in6_is_mc(dst)) {     /* (a group of any scope: out of the interface, no router) */
        struct netdev *d = oif ? dev_of(oif) : 0;
        if (!d && !oif && in6_is_mc(dst))       /* (a group, no interface named: the first one up, as Linux's ff00::/8 routes) */
            for (int i = 0; i < NETDEV_MAX && !d; i++)
                if (netdev_here(&netdevs[i]) && dev_ok(&netdevs[i]))
                    d = &netdevs[i];
        if (!d) {
            *err = in6_is_mc(dst) ? -ENETUNREACH : -EINVAL;     /* (a link's address needs its interface: Linux's EINVAL) */
            return 0;
        }
        if (!dev_ok(d))
            return 0;
        memcpy(hop, dst, 16);
        return d;
    }
    for (int i = 0; i < 64; i++) {      /* the rules by priority (net/fib.c's IPv6 list), as IPv4's */
        const struct fib_rule *u = fib_rule_at(i, 1);
        if (!u)
            break;
        if (!fib_rule_match(u, dst, 1, oif))
            continue;
        if (u->action == FR_UNREACHABLE || u->action == FR_BLACKHOLE || u->action == FR_PROHIBIT) {
            *err = u->action == FR_PROHIBIT ? -EACCES : u->action == FR_BLACKHOLE ? -EINVAL : -ENETUNREACH;
            return 0;
        }
        if (u->table == 255)
            continue;                   /* (local: ip6_is_ours decides, before a route is asked for) */
        struct r6 *r;
        struct netdev *d;
        int pl = table6_lookup(u->table, dst, oif, &r, &d);
        if (pl < 0 || pl <= u->suppress_plen)
            continue;
        if (r && r->type == RTN_THROW)
            continue;
        if (r && r->type != RTN_UNICAST) {
            *err = r->type == RTN_PROHIBIT ? -EACCES : r->type == RTN_BLACKHOLE ? -EINVAL : -EHOSTUNREACH;
            return 0;
        }
        if (!d)
            continue;
        memcpy(hop, r && !in6_is_any(r->gw) ? r->gw : dst, 16);
        if (r) {
            memcpy(route_src, r->src, 16);
            net_route_mtu = r->mtu, net_route_advmss = r->advmss, net_route_hops = r->hops;
        }
        return d;
    }
    return 0;
}

int ip6_route_add(const struct ip6_route_info *u, int replace, int excl)
{
    if (u->plen > 128 || (u->type == RTN_UNICAST && !dev_of(u->index)))
        return u->plen > 128 ? -EINVAL : -ENODEV;
    struct r6 *free_ = 0;
    for (int i = 0; i < R6_MAX; i++) {
        struct r6 *r = &routes[i];
        if (!r->used) {
            if (!free_)
                free_ = r;
            continue;
        }
        if (r->net == net_now() && r->table == u->table && r->plen == u->plen && in6_eq(r->dst, u->dst) &&
            r->metric == u->metric) {
            if (excl || !replace)
                return -EEXIST;
            free_ = r;
            break;
        }
    }
    if (!free_)
        return -ENOSPC;
    memset(free_, 0, sizeof *free_);
    free_->used = 1;
    free_->net = net_now();
    free_->plen = u->plen;
    free_->type = u->type;
    free_->protocol = u->protocol;
    free_->index = u->index;
    memcpy(free_->dst, u->dst, 16);
    memcpy(free_->gw, u->gw, 16);
    free_->metric = u->metric;
    free_->table = u->table;
    free_->nh_id = u->nh_id;
    free_->mtu = u->mtu, free_->advmss = u->advmss, free_->hops = u->hops;
    memcpy(free_->src, u->src, 16);
    free_->until = u->expires ? ticks + (uint64_t)u->expires * HZ : 0;
    return 0;
}

int ip6_route_del(const struct ip6_route_info *u)
{
    for (int i = 0; i < R6_MAX; i++) {
        struct r6 *r = &routes[i];
        if (r->used && r->net == net_now() && r->table == u->table && r->plen == u->plen && in6_eq(r->dst, u->dst) &&
            (!u->metric || r->metric == u->metric) && (!u->index || r->index == u->index) && (in6_is_any(u->gw) || in6_eq(r->gw, u->gw)) &&
            (!u->protocol || r->protocol == u->protocol) && (!u->nh_id || r->nh_id == u->nh_id)) {
            r->used = 0;
            return 0;
        }
    }
    return -ESRCH;
}

int ip6_nh_used(uint32_t id)
{
    for (int i = 0; i < R6_MAX; i++)
        if (routes[i].used && routes[i].net == net_now() && routes[i].nh_id == id)
            return 1;
    return 0;
}

void ip6_nh_changed(const struct nexthop *n, int gone)
{
    for (int i = 0; i < R6_MAX; i++) {
        struct r6 *r = &routes[i];
        if (!r->used || r->net != n->net || r->nh_id != n->id)
            continue;
        if (gone) {
            r->used = 0;
            continue;
        }
        memcpy(r->gw, n->gw, 16);
        r->index = n->oif;
        r->type = n->blackhole ? RTN_BLACKHOLE : RTN_UNICAST;
    }
}

int ip6_route_at(int i, struct ip6_route_info *out)
{
    if (i < 0 || i >= R6_MAX)
        return -1;
    struct r6 *r = &routes[i];
    if (!r->used || r->net != net_now())
        return 0;
    memset(out, 0, sizeof *out);
    out->plen = r->plen;
    out->type = r->type;
    out->protocol = r->protocol;
    out->index = r->index;
    memcpy(out->dst, r->dst, 16);
    memcpy(out->gw, r->gw, 16);
    out->metric = r->metric;
    out->table = r->table;
    out->nh_id = r->nh_id;
    out->mtu = r->mtu, out->advmss = r->advmss, out->hops = r->hops;
    memcpy(out->src, r->src, 16);
    out->expires = r->until ? (uint32_t)((r->until - ticks) / HZ) : 0;
    return 1;
}

/* the source for a packet to dst out of d (0: none) */
int ip6_src_for(const uint8_t *dst, int oif, uint8_t *src)
{
    if (in6_eq(dst, in6_loopback) || ip6_is_ours(dst)) {
        memcpy(src, in6_eq(dst, in6_loopback) ? in6_loopback : dst, 16);
        return in6_eq(dst, in6_loopback) ? loopback_ok() : 1;
    }
    uint8_t hop[16];
    int err;
    struct netdev *d = ip6_route(dst, oif, hop, &err);
    if (!d)
        return 0;
    if (!in6_is_any(route_src) && ip6_is_ours(route_src)) {
        memcpy(src, route_src, 16);
        return 1;
    }
    int want_ll = in6_is_ll(dst) || (in6_is_mc(dst) && mc_scope(dst) <= 2);
    struct a6 *best = 0;
    for (int i = 0; i < A6_MAX; i++) {          /* (RFC 6724, briefly: same scope, then the longest common prefix) */
        struct a6 *x = &addrs[i];
        if (!x->used || x->index != d->index || (x->pref && x->pref <= ticks) || !usable(x))
            continue;
        int ll = x->scope == 253;
        if (want_ll != ll && best && (best->scope == 253) == want_ll)
            continue;
        if (!best || (want_ll == ll && (best->scope == 253) != want_ll) ||
            (want_ll == ll && prefix_match(dst, x->a, x->plen) && !prefix_match(dst, best->a, best->plen)))
            best = x;
    }
    if (!best) {                                /* (none on it: another interface's global one, as Linux) */
        for (int i = 0; i < A6_MAX && !best && !want_ll; i++)
            if (addrs[i].used && addrs[i].scope != 253 && dev_ok(dev_of(addrs[i].index)) && usable(&addrs[i]))
                best = &addrs[i];
        if (!best)
            return 0;
    }
    memcpy(src, best->a, 16);
    return 1;
}

/* ---- path MTU (RFC 8201): what a Packet Too Big said, ten minutes ---- */

#define PMTU_MAX 32
static struct {
    uint8_t used;
    uint8_t dst[16];
    uint32_t mtu;
    uint64_t until;
    struct ns *net;
} pmtus[PMTU_MAX];

/* the MTU toward dst: a Packet Too Big's, or 0 (the interface's) */
int ip6_pmtu(const uint8_t *dst)
{
    for (int i = 0; i < PMTU_MAX; i++)
        if (pmtus[i].used && pmtus[i].net == net_now() && in6_eq(pmtus[i].dst, dst)) {
            if (ticks >= pmtus[i].until) {
                pmtus[i].used = 0;
                return 0;
            }
            return (int)pmtus[i].mtu;
        }
    return 0;
}

void ip6_pmtu_set(const uint8_t *dst, uint32_t mtu)
{
    if (mtu < 1280)
        mtu = 1280;                     /* (IPv6's minimum: no less, RFC 8200) */
    int at = -1;
    for (int i = 0; i < PMTU_MAX; i++)
        if (pmtus[i].used && pmtus[i].net == net_now() && in6_eq(pmtus[i].dst, dst))
            at = i;
    for (int i = 0; i < PMTU_MAX && at < 0; i++)
        if (!pmtus[i].used || ticks >= pmtus[i].until)
            at = i;
    if (at < 0) {
        at = 0;
        for (int i = 1; i < PMTU_MAX; i++)
            if (pmtus[i].until < pmtus[at].until)
                at = i;
    }
    pmtus[at].used = 1;
    pmtus[at].net = net_now();
    memcpy(pmtus[at].dst, dst, 16);
    pmtus[at].mtu = mtu;
    pmtus[at].until = ticks + 600 * HZ;
}

/* ---- checksums ---- */

uint32_t pseudo6_sum(const uint8_t *src, const uint8_t *dst, uint8_t nh, uint32_t len)
{
    uint32_t s = 0;
    for (int i = 0; i < 16; i += 2)
        s += (uint32_t)(src[i] << 8 | src[i + 1]) + (uint32_t)(dst[i] << 8 | dst[i + 1]);
    return s + (len >> 16) + (len & 0xFFFF) + nh;
}

/* ---- neighbours ---- */

#define ND_MAX CONFIG_ND_MAX            /* the profile's (Makefile default 32) */
static struct nd {
    uint8_t used, state, tries, perm;   /* state: 1 asking, 2 known; perm: ip neigh's, kept as set */
    int index;
    uint8_t a[16], mac[6];
    uint64_t when;                      /* asked or learned */
} nds[ND_MAX];

static struct nd *nd_find(int index, const uint8_t *a)
{
    for (int i = 0; i < ND_MAX; i++)
        if (nds[i].used && nds[i].index == index && in6_eq(nds[i].a, a))
            return &nds[i];
    return 0;
}

static struct nd *nd_new(int index, const uint8_t *a)
{
    struct nd *n = 0;
    for (int i = 0; i < ND_MAX && !n; i++)
        if (!nds[i].used)
            n = &nds[i];
    if (!n) {                           /* the oldest goes */
        n = &nds[0];
        for (int i = 1; i < ND_MAX; i++)
            if (!nds[i].perm && (n->perm || nds[i].when < n->when))
                n = &nds[i];            /* (all permanent: the first) */
    }
    memset(n, 0, sizeof *n);
    n->used = 1;
    n->index = index;
    memcpy(n->a, a, 16);
    n->when = ticks;
    return n;
}

int ip6_neigh_at(int i, int *index, uint8_t *a, uint8_t *mac, int *state)
{
    if (i < 0 || i >= ND_MAX)
        return -1;
    if (!nds[i].used)
        return 0;
    *index = nds[i].index;
    memcpy(a, nds[i].a, 16);
    memcpy(mac, nds[i].mac, 6);
    *state = nds[i].perm ? 3 : nds[i].state;
    return 1;
}

static void mc_mac(const uint8_t *a, uint8_t *mac)
{
    mac[0] = 0x33, mac[1] = 0x33;
    memcpy(mac + 2, a + 12, 4);
}

static void solicited(const uint8_t *a, uint8_t *out)
{
    static const uint8_t pre[13] = { 0xFF, 0x02, [11] = 1, [12] = 0xFF };
    memcpy(out, pre, 13);
    memcpy(out + 13, a + 13, 3);
}

/* ---- sending ---- */

static int frame_out(struct netdev *d, const uint8_t *mac, const uint8_t *pkt, size_t len)
{
    if (len > (size_t)NETDEV_MTU(d))
        return -EMSGSIZE;
    return net_eth_send(d, mac, ETH_P_IPV6, pkt, len) < 0 ? -ENOBUFS : 0;
}

static void icmp6_send(int oif, const uint8_t *src, const uint8_t *dst, int hlim, uint8_t *msg, size_t len);

static void nd_solicit(struct netdev *d, const uint8_t *target)
{
    uint8_t m[32], dst[16], src[16];
    memset(m, 0, sizeof m);
    m[0] = 135;
    memcpy(m + 8, target, 16);
    m[24] = 1, m[25] = 1;               /* source link-layer address */
    memcpy(m + 26, d->mac, 6);
    solicited(target, dst);
    if (!ip6_src_for(dst, d->index, src))
        memset(src, 0, 16);
    icmp6_send(d->index, src, dst, 255, m, sizeof m);
}

/* duplicate address detection's solicitation: from ::, no link-layer option */
static void dad_send(struct netdev *d, const uint8_t *a)
{
    if (!d->up)
        return;
    uint8_t m[24], dst[16];
    memset(m, 0, sizeof m);
    m[0] = 135;
    memcpy(m + 8, a, 16);
    solicited(a, dst);
    icmp6_send(d->index, in6_any, dst, 255, m, sizeof m);
}

/* a whole packet out of d to the next hop (resolved, or parked while asked) */
static int xmit6(struct netdev *d, const uint8_t *hop, const uint8_t *pkt, size_t len);

/* bigger than the path's MTU: fragments (RFC 8200 4.5), each a multiple of
   8 bytes of the data but the last, behind our 40-byte header (we add no
   extension headers: all of it is unfragmentable) */
static int frag_out6(struct netdev *d, const uint8_t *hop, const uint8_t *orig, size_t len, size_t mtu)
{
    static uint32_t next_id;
    static uint8_t f[ETH_MTU];
    /* its own copy first: a neighbour solicitation for the first fragment
       goes through ip6_send, whose buffer the packet may be in */
    uint8_t *pkt = kmalloc(len);
    if (!pkt)
        return -ENOBUFS;
    memcpy(pkt, orig, len);
    if (!next_id)
        next_id = (uint32_t)random_u64() | 1;
    uint32_t id = next_id++;
    size_t chunk = (mtu - 48) & ~(size_t)7, data = len - 40;
    for (size_t off = 0; off < data; off += chunk) {
        size_t n = data - off < chunk ? data - off : chunk;
        int more = off + n < data;
        memcpy(f, pkt, 40);
        f[4] = (uint8_t)((8 + n) >> 8), f[5] = (uint8_t)(8 + n);
        f[6] = 44;                      /* fragment */
        f[40] = pkt[6], f[41] = 0;
        f[42] = (uint8_t)(off >> 8), f[43] = (uint8_t)((off & 0xF8) | (more ? 1 : 0));
        f[44] = (uint8_t)(id >> 24), f[45] = (uint8_t)(id >> 16), f[46] = (uint8_t)(id >> 8), f[47] = (uint8_t)id;
        memcpy(f + 48, pkt + 40 + off, n);
        int r = xmit6(d, hop, f, 48 + n);
        if (r < 0) {
            kfree(pkt);
            return r;
        }
    }
    kfree(pkt);
    return 0;
}

int ip6_dontfrag;                       /* the sender's IPV6_DONTFRAG: too big is EMSGSIZE, never fragments */

/* the filter's output hooks on the whole packet, then out: fragmented if
   bigger than the path's MTU (TCP's never: its MSS keeps it under) */
static int out_dev(struct netdev *d, const uint8_t *hop, const uint8_t *pkt, size_t len)
{
    size_t mtu = (size_t)route_mtu(d);
    int pm = ip6_pmtu(pkt + 24);
    if (pm && (size_t)pm < mtu)
        mtu = (size_t)pm;
    if (len > mtu && (pkt[6] == IPPROTO_TCP || ip6_dontfrag || mtu < 56))
        return -EMSGSIZE;
    if (!nft_hook6(NFT_OUTPUT, pkt, len, 0, d->index) || !nft_hook6(NFT_POSTROUTING, pkt, len, 0, d->index) ||
        !cg_out(pkt, len, d->index))
        return IP_FILTERED;
    if (len > mtu)
        return frag_out6(d, hop, pkt, len, mtu);
    return xmit6(d, hop, pkt, len);
}

static int xmit6(struct netdev *d, const uint8_t *hop, const uint8_t *pkt, size_t len)
{
    if (d->l3)
        return net_eth_send(d, 0, ETH_P_IPV6, pkt, len) < 0 ? -ENOBUFS : 0;
    uint8_t mac[6];
    if (in6_is_mc(hop)) {
        mc_mac(hop, mac);
        return frame_out(d, mac, pkt, len);
    }
    if (d->noarp)
        return frame_out(d, d->mac, pkt, len);
    struct nd *n = nd_find(d->index, hop);
    if (n && n->state == 2)
        return frame_out(d, n->mac, pkt, len);
    if (!n) {
        n = nd_new(d->index, hop);
        n->state = 1;
    }
    net_park(d->index, 1, hop, pkt, len);       /* (asked for below, and by ip6_timer) */
    if (n->tries == 0) {
        n->tries = 1;
        n->when = ticks;
        nd_solicit(d, hop);
    }
    return 0;
}

static void loop6(const uint8_t *pkt, size_t len);

/* a whole packet, its header filled in by the caller; to dst. oif: its
   interface if the caller knows it (a link's address), else 0 */
static int output6(uint8_t *pkt, size_t len, int oif);

/* (what it sends to ourselves handled once it is done with pkt, as ip_send) */
int ip6_output(uint8_t *pkt, size_t len, int oif)
{
    net_loop_defer(1);
    int r = output6(pkt, len, oif);
    net_mc_noloop = 0;
    net_fl = (struct net_flow){ 0 };
    net_loop_defer(0);
    return r;
}

int ip6_hops(const uint8_t *dst, int oif)
{
    uint8_t hop[16];
    int err;
    if (in6_is_any(dst))
        return net_nif()->hlim6[0];
    if (ip6_is_ours(dst) || in6_eq(dst, in6_loopback))
        return net_nif()->hlim6[2];
    struct netdev *d = ip6_route(dst, oif, hop, &err);
    return !d ? net_nif()->hlim6[0] : net_route_hops ? net_route_hops : d->conf[NC_HOP_LIMIT];
}

static int hops_free;                   /* ip6_send's sender named no hop limit: a route's, if it has one */

static int output6(uint8_t *pkt, size_t len, int oif)
{
    int any_hops = hops_free;
    hops_free = 0;
    const uint8_t *dst = pkt + 24;
    if (len > 40 + 65535)
        return -EMSGSIZE;
    if (ip6_is_ours(dst) || in6_eq(dst, in6_loopback)) {
        if (in6_eq(dst, in6_loopback) && !loopback_ok())
            return -ENETUNREACH;
        if (!nft_hook6(NFT_OUTPUT, pkt, len, 0, 1) || !nft_hook6(NFT_POSTROUTING, pkt, len, 0, 1) || !cg_out(pkt, len, 1))
            return IP_FILTERED;
        loop6(pkt, len);
        return 0;
    }
    uint8_t hop[16];
    int err;
    net_flow_of(pkt + 8, 1, pkt[6], (uint8_t)(pkt[0] << 4 | pkt[1] >> 4), pkt + 40, len - 40);
    struct netdev *d = ip6_route(dst, oif, hop, &err);
    if (!d)
        return err;
    if (any_hops)
        pkt[7] = net_route_hops ? (uint8_t)net_route_hops : d->conf[NC_HOP_LIMIT];
    if (in6_is_mc(dst) && mc_scope(dst) == 1) {
        loop6(pkt, len);                /* (interface-local: stays here) */
        return 0;
    }
    if (in6_is_mc(dst) && !net_mc_noloop && sock6_mc_joined(dst, d->index))
        loop6(pkt, len);                /* (a group joined here too: a copy to ourselves, IPV6_MULTICAST_LOOP's default) */
    return out_dev(d, hop, pkt, len);
}

static int send_at(const uint8_t *src, const uint8_t *dst, int oif, uint8_t nh, int hlim, const void *payload,
                   size_t len, uint8_t *pkt)
{
    if (len > 65535 || len > NET_DGRAM)
        return -EMSGSIZE;
    uint8_t s[16];
    if (!src || in6_is_any(src)) {
        if (!ip6_src_for(dst, oif, s))
            return -ENETUNREACH;
        src = s;
    }
    pkt[0] = (uint8_t)(0x60 | net_tx_opt.tos >> 4), pkt[1] = (uint8_t)(net_tx_opt.tos << 4), pkt[2] = 0, pkt[3] = 0;
    pkt[4] = (uint8_t)(len >> 8), pkt[5] = (uint8_t)len;
    pkt[6] = nh;
    hlim = net_tx_opt.ttl ? net_tx_opt.ttl : hlim;
    net_tx_opt = (struct net_tx_opt){ 0 };
    pkt[7] = (uint8_t)(hlim > 0 ? hlim : net_nif()->hlim6[2]);      /* (output6: its interface's, else lo's) */
    memcpy(pkt + 8, src, 16);
    memcpy(pkt + 24, dst, 16);
    if (payload != pkt + 40)            /* (ip6_send_in's: in place already) */
        memcpy(pkt + 40, payload, len);
    hops_free = hlim <= 0;
    return ip6_output(pkt, 40 + len, oif);
}

int ip6_send(const uint8_t *src, const uint8_t *dst, int oif, uint8_t nh, int hlim, const void *payload, size_t len)
{
    static uint8_t pkt[40 + NET_DGRAM];
    return send_at(src, dst, oif, nh, hlim, payload, len, pkt);
}

/* of a payload already behind room for the header, the 40 bytes before seg */
int ip6_send_in(const uint8_t *src, const uint8_t *dst, int oif, uint8_t nh, int hlim, uint8_t *seg, size_t len)
{
    return send_at(src, dst, oif, nh, hlim, seg, len, seg - 40);
}

static void icmp6_send(int oif, const uint8_t *src, const uint8_t *dst, int hlim, uint8_t *msg, size_t len)
{
    uint8_t s[16];
    if (!src || in6_is_any(src)) {
        if (!ip6_src_for(dst, oif, s))
            memset(s, 0, 16);
        src = s;
    }
    msg[2] = msg[3] = 0;
    uint16_t c = inet_checksum(msg, len, pseudo6_sum(src, dst, IPPROTO_ICMPV6, (uint32_t)len));
    memcpy(msg + 2, &c, 2);
    ip6_send(src, dst, oif, IPPROTO_ICMPV6, hlim, msg, len);
}

/* an ICMPv6 error about pkt (as RFC 4443: never about an error, a
   multicast destination (but packet too big), or an unspecified or
   multicast source; rate limited) */
static struct net_rate err_rate;
void icmp6_error(const uint8_t *pkt, size_t len, int iif, uint8_t type, uint8_t code, uint32_t info)
{
    const uint8_t *src = pkt + 8, *dst = pkt + 24;
    if (len < 40 || in6_is_any(src) || in6_is_mc(src) || (in6_is_mc(dst) && type != 2))
        return;
    if (pkt[6] == IPPROTO_ICMPV6 && len > 40 && pkt[40] < 128)
        return;
    if (!net_rate_ok(&err_rate, 100, 20))
        return;
    static uint8_t m[1280 - 40];
    size_t q = len < sizeof m - 8 ? len : sizeof m - 8;
    memset(m, 0, 8);
    m[0] = type, m[1] = code;
    m[4] = (uint8_t)(info >> 24), m[5] = (uint8_t)(info >> 16), m[6] = (uint8_t)(info >> 8), m[7] = (uint8_t)info;
    memcpy(m + 8, pkt, q);
    icmp6_send(in6_is_ll(src) ? iif : 0, ip6_is_ours(dst) ? dst : 0, src, 0, m, 8 + q);
}

/* ---- receiving ---- */

static void nd_learn(struct netdev *d, const uint8_t *a, const uint8_t *mac, int create)
{
    struct nd *n = nd_find(d->index, a);
    if ((!n && !create) || (n && n->perm))
        return;
    if (!n)
        n = nd_new(d->index, a);
    memcpy(n->mac, mac, 6);
    n->state = 2;
    n->when = ticks;
    n->tries = 0;
    uint8_t to[16], m[6];               /* (a and mac may be in a frame that goes meanwhile) */
    memcpy(to, a, 16);
    memcpy(m, mac, 6);
    for (struct parked *p; (p = net_unpark(d->index, 1, to)); kfree(p))
        frame_out(d, m, p->data, p->len);
}

int ip6_neigh_drop(struct netdev *d, const uint8_t *a)
{
    struct nd *n = nd_find(d->index, a);
    if (!n)
        return -ENOENT;
    n->used = 0;
    return 0;
}

int ip6_neigh_set(struct netdev *d, const uint8_t *a, const uint8_t *mac, int perm)
{
    struct nd *n = nd_find(d->index, a);
    if (n)
        n->perm = 0;
    int left = 0;
    for (int i = 0; i < ND_MAX; i++)
        left += !nds[i].used || !nds[i].perm;
    if (!n && !left)
        return -ENOSPC;
    nd_learn(d, a, mac, 1);
    n = nd_find(d->index, a);
    if (n)
        n->perm = (uint8_t)perm;
    return 0;
}

void ip6_neigh_flush(int index)
{
    for (int i = 0; i < ND_MAX; i++)
        if (nds[i].used && nds[i].index == index)
            nds[i].used = 0;
}

/* an ND option of type t in opts, its body (len bytes at least), or 0 */
static const uint8_t *nd_opt(const uint8_t *o, size_t n, uint8_t t, size_t need)
{
    while (n >= 8) {
        size_t l = (size_t)o[1] * 8;
        if (!l || l > n)
            return 0;
        if (o[0] == t && l >= need + 2)
            return o + 2;
        o += l;
        n -= l;
    }
    return 0;
}

static void eui64(const uint8_t *mac, uint8_t *iid)
{
    iid[0] = mac[0] ^ 2, iid[1] = mac[1], iid[2] = mac[2], iid[3] = 0xFF;
    iid[4] = 0xFE, iid[5] = mac[3], iid[6] = mac[4], iid[7] = mac[5];
}

static void ra_rx(struct netdev *d, const uint8_t *src, const uint8_t *m, size_t len)
{
    if (len < 16 || !in6_is_ll(src) || d->l3 || !d->conf[NC_ACCEPT_RA])
        return;
    uint16_t life = (uint16_t)(m[6] << 8 | m[7]);
    if (m[4])
        d->conf[NC_HOP_LIMIT] = m[4];
    const uint8_t *o = m + 16;
    size_t on = len - 16;
    const uint8_t *ll = nd_opt(o, on, 1, 6);
    if (ll)
        nd_learn(d, src, ll, 1);
    struct ip6_route_info r;
    memset(&r, 0, sizeof r);
    r.type = RTN_UNICAST, r.protocol = 9 /* RTPROT_RA */, r.index = d->index, r.metric = 1024, r.table = 254;
    memcpy(r.gw, src, 16);
    if (life)
        r.expires = life, ip6_route_add(&r, 1, 0);
    else
        ip6_route_del(&r);
    while (on >= 8) {                   /* prefix information: SLAAC */
        size_t l = (size_t)o[1] * 8;
        if (!l || l > on)
            break;
        if (o[0] == 3 && l == 32 && o[2] == 64 && d->conf[NC_AUTOCONF] && (o[3] & 0x40) && !in6_is_ll(o + 16)) {
            uint32_t valid = (uint32_t)o[4] << 24 | (uint32_t)o[5] << 16 | (uint32_t)o[6] << 8 | o[7];
            uint32_t pref = (uint32_t)o[8] << 24 | (uint32_t)o[9] << 16 | (uint32_t)o[10] << 8 | o[11];
            uint8_t a[16];
            memcpy(a, o + 16, 8);
            eui64(d->mac, a + 8);
            if (valid && pref <= valid)
                ip6_addr_add(d->index, a, 64, 0 /* dynamic */, valid, pref);
            else if (!valid)
                ip6_addr_del(d->index, a, 64);
        } else if (o[0] == 5 && l == 8) {
            uint32_t mtu = (uint32_t)o[4] << 24 | (uint32_t)o[5] << 16 | (uint32_t)o[6] << 8 | o[7];
            (void)mtu;                  /* (the link's MTU: kept as the device's) */
        }
        o += l;
        on -= l;
    }
}

static void icmp6_rx(struct netdev *d, const uint8_t *pkt, const uint8_t *m, size_t len, int iif)
{
    const uint8_t *src = pkt + 8, *dst = pkt + 24;
    if (len < 4 || inet_checksum(m, len, pseudo6_sum(src, dst, IPPROTO_ICMPV6, (uint32_t)len)) != 0)
        return;
    int hl = pkt[7];
    switch (m[0]) {
    case 128: {                         /* echo request */
        if (len < 8)
            return;
        static uint8_t r[NET_DGRAM];
        if (len > sizeof r)
            return;
        memcpy(r, m, len);
        r[0] = 129;
        icmp6_send(iif, in6_is_mc(dst) ? 0 : dst, src, 0, r, len);
        break;
    }
    case 134:                           /* router advertisement */
        if (d && hl == 255 && m[1] == 0)
            ra_rx(d, src, m, len);
        break;
    case 135: {                         /* neighbour solicitation */
        if (!d || hl != 255 || len < 24 || in6_is_mc(m + 8) || d->l3)
            return;
        struct a6 *x = addr_find(d->index, m + 8);
        const uint8_t *ll = nd_opt(m + 24, len - 24, 1, 6);
        if (ll && !in6_is_any(src))
            nd_learn(d, src, ll, x != 0);
        if (!x)
            return;
        if (!usable(x)) {               /* ours being checked: another host's DAD for it, ours fails (RFC 4862) */
            if (in6_is_any(src) && !x->dadfailed) {
                x->dadfailed = 1, tell(x, 0);
                kprintf("rainyday: %s: IPv6 address taken by another host (DAD), not used\n", d->name);
            }
            return;
        }
        uint8_t a[32];
        memset(a, 0, sizeof a);
        a[0] = 136;
        a[4] = in6_is_any(src) ? 0x20 : 0x60;  /* solicited (unless DAD's), override */
        memcpy(a + 8, m + 8, 16);
        a[24] = 2, a[25] = 1;           /* target link-layer address */
        memcpy(a + 26, d->mac, 6);
        static const uint8_t all[16] = { 0xFF, 2, [15] = 1 };
        icmp6_send(d->index, m + 8, in6_is_any(src) ? all : src, 255, a, sizeof a);
        break;
    }
    case 136: {                         /* neighbour advertisement */
        if (!d || hl != 255 || len < 24 || d->l3)
            return;
        const uint8_t *ll = nd_opt(m + 24, len - 24, 2, 6);
        struct a6 *x = addr_find(d->index, m + 8);
        if (x && !x->dadfailed && (!usable(x) || !ll || memcmp(ll, d->mac, 6))) {
            x->dadfailed = 1, tell(x, 0);   /* another host says it has our address */
            kprintf("rainyday: %s: IPv6 address taken by another host (DAD), not used\n", d->name);
            break;
        }
        if (ll)
            nd_learn(d, m + 8, ll, 0);
        break;
    }
    case 1: case 2: case 3: case 4:     /* errors: to the sockets (ip6_err_rx) */
        if (len >= 8 + 40)
            ip6_err_rx(src, m, len);
        break;
    default:
        break;
    }
    icmp6_raw_rx(pkt, m, len);          /* ping and raw ICMPv6 sockets */
}

/* is dst for us on d (unicast ours, or a group we are in)? */
static int to_us6(struct netdev *d, const uint8_t *dst, int iif)
{
    if (!in6_is_mc(dst))
        return ip6_is_ours(dst);
    static const uint8_t all1[16] = { 0xFF, 1, [15] = 1 }, all2[16] = { 0xFF, 2, [15] = 1 };
    if (in6_eq(dst, all1) || in6_eq(dst, all2))
        return 1;
    if (sock6_mc_joined(dst, d ? iif : 1))
        return 1;                       /* (a group a socket joined) */
    if (in6_is_mc(dst) && dst[1] == 2 && dst[11] == 1 && dst[12] == 0xFF) {  /* solicited-node */
        for (int i = 0; i < A6_MAX; i++)
            if (addrs[i].used && (d ? addrs[i].index == iif : dev_of(addrs[i].index) != 0) && memcmp(addrs[i].a + 13, dst + 13, 3) == 0)
                return 1;
    }
    return 0;
}

/* a fragment to us: kept, or the packet whole again (*whole, kmalloc'd:
   the caller frees it). Returns the length to go on with, 0 when none
   (kept, dropped). Before the filter sees anything, as Linux's defrag. */
static size_t defrag6(const uint8_t *pkt, size_t len, uint8_t **whole)
{
    *whole = 0;
    uint8_t nh = pkt[6];
    size_t at = 40, prev = 6;
    for (int k = 0; k < 8 && (nh == 0 || nh == 43 || nh == 60); k++) {
        if (at + 8 > len || (nh == 0 && at != 40))
            return len;                 /* (left to the parse after: dropped there) */
        size_t el = ((size_t)pkt[at + 1] + 1) * 8;
        if (at + el > len)
            return len;
        nh = pkt[at];
        prev = at;
        at += el;
    }
    if (nh != 44)
        return len;
    if (at + 8 > len || at > 128)
        return 0;
    uint8_t head[128];
    memcpy(head, pkt, at);
    head[prev] = pkt[at];               /* (the header before: now the fragment's next header) */
    size_t off = (size_t)(pkt[at + 2] << 8 | (pkt[at + 3] & 0xF8));
    int more = pkt[at + 3] & 1;
    uint32_t id = (uint32_t)pkt[at + 4] << 24 | (uint32_t)pkt[at + 5] << 16 | (uint32_t)pkt[at + 6] << 8 | pkt[at + 7];
    long r = frag_in(1, pkt + 8, pkt + 24, id, pkt[at], head, at, off, more, pkt + at + 8, len - at - 8, whole);
    if (r <= 0)
        return 0;
    (*whole)[4] = (uint8_t)((r - 40) >> 8), (*whole)[5] = (uint8_t)(r - 40);
    return (size_t)r;
}

static void rx6(struct netdev *d, const uint8_t *pkt, size_t len, int iif);

void ip6_rx_local(struct netdev *d, const uint8_t *pkt, size_t len, int iif)
{
    if (len < 40 || (pkt[0] >> 4) != 6)
        return;
    size_t plen = (size_t)pkt[4] << 8 | pkt[5];
    if (40 + plen > len)
        return;
    len = 40 + plen;
    uint8_t *whole = 0;
    if (to_us6(d, pkt + 24, iif) && !(len = defrag6(pkt, len, &whole)))
        return;
    rx6(d, whole ? whole : pkt, len, iif);
    kfree(whole);
}

static void rx6(struct netdev *d, const uint8_t *pkt, size_t len, int iif)
{
    const uint8_t *src = pkt + 8, *dst = pkt + 24;
    if (!nft_hook6(NFT_PREROUTING, pkt, len, iif, 0))
        return;
    if (!to_us6(d, dst, iif))
        return;                         /* (not a router: nothing forwarded) */
    /* the upper layer: past the extension headers */
    uint8_t nh = pkt[6];
    size_t at = 40;
    for (int k = 0; k < 8 && (nh == 0 || nh == 43 || nh == 60); k++) {
        if (at + 8 > len || (nh == 0 && at != 40))
            return;
        size_t el = ((size_t)pkt[at + 1] + 1) * 8;
        if (at + el > len)
            return;
        nh = pkt[at];
        at += el;
    }
    if (nh == 44 || nh == 0 || nh == 43 || nh == 60)
        return;                         /* (a fragment: not reassembled; too many headers) */
    if (!nft_hook6(NFT_INPUT, pkt, len, iif, 0))
        return;
    const uint8_t *l4 = pkt + at;
    size_t l4len = len - at;
    net_rx_pkt = (struct rx_pkt){ pkt, len, iif };
    int raw = raw6_rx(pkt, len, nh, l4, l4len);
    switch (nh) {
    case IPPROTO_ICMPV6:
        icmp6_rx(d, pkt, l4, l4len, iif);
        break;
    case IPPROTO_UDP:
        if (!udp6_rx(pkt, l4, l4len, iif) && !in6_is_mc(dst))
            icmp6_error(pkt, len, iif, 1, 4, 0);        /* port unreachable */
        break;
    case IPPROTO_TCP:
        tcp6_rx(pkt, l4, l4len, iif);
        break;
    case 59:                            /* no next header */
        break;
    default:
        if (!raw)
            icmp6_error(pkt, len, iif, 4, 1, (uint32_t)(at == 40 ? 6 : at));   /* unknown next header */
        break;
    }
    (void)src;
}

/* from an interface: not from ourselves, not to or from ::1, not from a multicast address */
void ip6_rx_wire(struct netdev *d, const uint8_t *pkt, size_t len)
{
    if (len < 40 || d->conf[NC_DISABLE6])
        return;
    const uint8_t *src = pkt + 8, *dst = pkt + 24;
    if (in6_is_mc(src) || in6_eq(src, in6_loopback) || in6_eq(dst, in6_loopback) || in6_is_v4mapped(src) ||
        in6_is_v4mapped(dst))
        return;
    if (!in6_is_any(src) && addr_find(-1, src))
        return;                         /* (our own address back: a loop, or a spoof) */
    ip6_rx_local(d, pkt, len, d->index);
}

/* ---- the loop queue: our own packets, received at the next chance (as IPv4's) ---- */

static void loop6(const uint8_t *pkt, size_t len)
{
    net_loop_send(pkt, len);            /* (net.c's queue: it calls ip6_rx_local for version 6) */
}

/* ---- the timer ---- */

/* an interface's link-local address, and with it the routers asked for;
   addr_gen_mode 1: not one of ours, but the one a program gives it */
static void ll_make(struct netdev *d, int slot)
{
    if (d->conf[NC_ADDR_GEN]) {
        int there = 0;
        for (int i = 0; i < A6_MAX; i++)
            there |= addrs[i].used && addrs[i].index == d->index && in6_is_ll(addrs[i].a) && usable(&addrs[i]);
        if (!there)
            return;
    } else {
        uint8_t a[16];
        memset(a, 0, 16);
        a[0] = 0xFE, a[1] = 0x80;
        eui64(d->mac, a + 8);
        ip6_addr_add(d->index, a, 64, 0x80 /* permanent */, 0xFFFFFFFFu, 0xFFFFFFFFu);
    }
    ll_done[slot] = 1;
    rs_left[slot] = d->noarp ? 0 : 3;                  /* router solicitations: three, 4 s apart (RFC 4861) */
    rs_next[slot] = ticks;
}

static void rs_send(struct netdev *d)
{
    uint8_t m[16], src[16];
    static const uint8_t routers[16] = { 0xFF, 2, [15] = 2 };
    memset(m, 0, sizeof m);
    m[0] = 133;
    m[8] = 1, m[9] = 1;
    memcpy(m + 10, d->mac, 6);
    if (!ip6_src_for(routers, d->index, src))
        return;
    icmp6_send(d->index, src, routers, 255, m, sizeof m);
}

void ip6_timer(void)
{
    static uint64_t last;
    if (ticks - last < HZ / 10)
        return;                         /* (ten times a second is enough; ticks may go on by many at once) */
    last = ticks;
    struct ns *was = net_ctx;
    for (int i = 0; i < NETDEV_MAX; i++) {
        struct netdev *d = &netdevs[i];
        if (!d->used) {
            ll_done[i] = 0;
            continue;
        }
        net_ctx = d->net;
        if (!ll_done[i] && d->up && !d->l3 && !d->conf[NC_DISABLE6] && (d->mac[0] | d->mac[1] | d->mac[2] | d->mac[3] | d->mac[4] | d->mac[5]))
            ll_make(d, i);
        if (ll_done[i] && rs_left[i] && d->up && d->conf[NC_ACCEPT_RA] && ticks >= rs_next[i]) {
            rs_send(d);
            rs_left[i]--;
            rs_next[i] = ticks + 4 * HZ;
        }
    }
    for (int i = 0; i < A6_MAX; i++)
        if (addrs[i].used) {
            struct netdev *d = netdev_any(addrs[i].index);
            int ended = addrs[i].valid && addrs[i].valid <= ticks, ready = addrs[i].tentative && ticks >= addrs[i].tentative;
            net_ctx = d ? d->net : was;
            if (ready)
                addrs[i].tentative = 0;
            if (ended || (ready && !addrs[i].dadfailed))
                tell(&addrs[i], ended);
            if (ended)
                addrs[i].used = 0;
        }
    for (int i = 0; i < R6_MAX; i++)
        if (routes[i].used && routes[i].until && routes[i].until <= ticks) {
            struct ip6_route_info o;
            net_ctx = routes[i].net;
            routes[i].until = ticks;
            if (ip6_route_at(i, &o) == 1)
                nl_route6_notice(&o, 1);
            routes[i].used = 0;
        }
    for (int i = 0; i < ND_MAX; i++) {
        struct nd *n = &nds[i];
        if (!n->used)
            continue;
        struct netdev *d = netdev_any(n->index);
        net_ctx = d ? d->net : was;
        if (n->state == 1 && ticks - n->when >= HZ) {       /* asked: again each second, three times */
            if (!d || n->tries >= 3) {
                for (struct parked *p; (p = net_unpark(n->index, 1, n->a)); kfree(p))   /* gone: address unreachable to its senders */
                    icmp6_error(p->data, p->len, n->index, 1, 3, 0);
                n->used = 0;
                continue;
            }
            n->tries++;
            n->when = ticks;
            nd_solicit(d, n->a);
        } else if (n->state == 2 && !n->perm && ticks - n->when > 300 * HZ) {
            n->used = 0;                /* (stale: asked again when next needed) */
        }
    }
    net_ctx = was;
}

/* a namespace gone: its routes (those of no interface) and paths */
void ip6_ns_gone(struct ns *n)
{
    for (int i = 0; i < R6_MAX; i++)
        if (routes[i].used && routes[i].net == n)
            routes[i].used = 0;
    for (int i = 0; i < PMTU_MAX; i++)
        if (pmtus[i].used && pmtus[i].net == n)
            pmtus[i].used = 0;
}

/* an interface going: its addresses, routes and neighbours with it */
void ip6_dev_gone(int index)
{
    for (int i = 0; i < A6_MAX; i++)
        if (addrs[i].used && addrs[i].index == index) {
            tell(&addrs[i], 1);
            addrs[i].used = 0;
        }
    for (int i = 0; i < R6_MAX; i++)
        if (routes[i].index == index && routes[i].type == RTN_UNICAST)
            routes[i].used = 0;
    for (int i = 0; i < ND_MAX; i++)
        if (nds[i].index == index)
            nds[i].used = 0;
    if (index >= NETDEV_INDEX0 && index < NETDEV_INDEX0 + NETDEV_MAX)
        ll_done[index - NETDEV_INDEX0] = 0;
}

/* disable_ipv6: on, what IPv6 had on it goes; off, it starts anew (a
   link-local address, by the timer, when it is up) */
void ip6_disable(struct netdev *d, int off)
{
    if (off == d->conf[NC_DISABLE6])
        return;
    d->conf[NC_DISABLE6] = (uint8_t)off;
    ip6_dev_gone(d->index);
}

/* addr_gen_mode: from 1 to 0 an interface gets its link-local address (by
   the timer, when it is up); to 1 what it has stays, as on Linux */
void ip6_addr_gen(struct netdev *d, int mode)
{
    if (!mode && d->conf[NC_ADDR_GEN])
        ll_done[d->index - NETDEV_INDEX0] = 0;
    d->conf[NC_ADDR_GEN] = (uint8_t)mode;
}

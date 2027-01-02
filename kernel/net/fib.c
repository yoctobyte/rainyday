/* Rainyday: IPv4 routing tables and rules (Linux's policy routing, as far
   as tailscaled and `ip route`/`ip rule` use it; ticket 0164).

   A rule, in priority order, matches all packets or those with a socket's
   mark (fwmark/mask, SO_MARK), possibly inverted, and then looks up a
   table or answers unreachable or blackhole. A table lookup takes the
   longest prefix (the lowest metric among equals). A "throw" route goes on
   to the next rule. suppress_prefixlength N ignores a match of N bits or
   fewer (tailscale's "lookup main suppress_prefixlength 0": main's
   default route does not count). Table main (254) holds, besides the
   routes added to it, each up interface's subnet and the default route
   through netif.gw, as before. With no rule added, the rules are Linux's
   defaults (0 local, 32766 main, 32767 default), and a lookup is as it
   was. A route is its network namespace's (net), and so are the rules, kept
   by it once changed (netif.rules). A rule may also ask for a source, a
   destination, interfaces, a TOS, a protocol, ports or the socket's uids
   (net_fl: who sends says). No multipath. */
#include <stdint.h>
#include "net.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"

#define ROUTE_MAX 256
#define RULE_MAX  64
#define T_MAIN    254
#define T_LOCAL   255
#define T_DEFAULT 253

uint32_t net_route_src;
static int route_err = -ENETUNREACH;    /* why the last lookup found no way */

int net_noroute(void)
{
    int e = route_err;
    route_err = -ENETUNREACH;
    return e;
}
int net_route_mtu, net_route_advmss, net_route_hops;

int route_mtu(const struct netdev *d)
{
    int m = NETDEV_MTU(d);
    return net_route_mtu && net_route_mtu < m ? net_route_mtu : m;
}

static struct fib_route routes[ROUTE_MAX];
#define DEFAULTS 3                      /* (IPv6's third is not used) */
static const struct fib_rule rules4_default[DEFAULTS] = {
    { .used = 1, .protocol = 2, .prio = 0, .table = T_LOCAL, .action = FR_TO_TBL, .suppress_plen = -1 },
    { .used = 1, .protocol = 2, .prio = 32766, .table = T_MAIN, .action = FR_TO_TBL, .suppress_plen = -1 },
    { .used = 1, .protocol = 2, .prio = 32767, .table = T_DEFAULT, .action = FR_TO_TBL, .suppress_plen = -1 },
};
static const struct fib_rule rules6_default[DEFAULTS] = {     /* IPv6's (0165): Linux's two, local and main */
    { .used = 1, .protocol = 2, .prio = 0, .table = T_LOCAL, .action = FR_TO_TBL, .suppress_plen = -1 },
    { .used = 1, .protocol = 2, .prio = 32766, .table = T_MAIN, .action = FR_TO_TBL, .suppress_plen = -1 },
};

struct net_flow net_fl;

/* net_fl from a packet about to be routed: its source (unless the socket
   left it open), protocol and ports */
void net_flow_of(const uint8_t *src, int six, uint8_t proto, uint8_t tos, const uint8_t *l4, size_t len)
{
    if (!net_fl.nosrc) {
        memset(net_fl.src, 0, 16);
        memcpy(net_fl.src, src, six ? 16 : 4);
    }
    net_fl.proto = proto;
    net_fl.tos = tos;
    net_fl.sport = net_fl.dport = 0;
    if ((proto == IPPROTO_TCP || proto == IPPROTO_UDP) && len >= 4) {
        net_fl.sport = (uint16_t)(l4[0] << 8 | l4[1]);
        net_fl.dport = (uint16_t)(l4[2] << 8 | l4[3]);
    }
}

static int in_prefix(const uint8_t *a, const uint8_t *p, int len)
{
    int n = len / 8;
    return memcmp(a, p, (size_t)n) == 0 && (!(len & 7) || ((a[n] ^ p[n]) >> (8 - (len & 7))) == 0);
}

static int dev_is(int index, const char *name)
{
    struct netdev *d = index == 1 ? 0 : netdev_by_index(index);
    return strcmp(index == 1 ? "lo" : d ? d->name : "", name) == 0;
}

/* the packet of net_fl and net_tx_mark, to dst (oif: the interface its
   sender is bound to), is one u is for */
int fib_rule_match(const struct fib_rule *u, const uint8_t *dst, int six, int oif)
{
    (void)six;
    int m = (!u->fwmask || (net_tx_mark & u->fwmask) == u->fwmark) && in_prefix(net_fl.src, u->src, u->src_len) &&
            in_prefix(dst, u->dst, u->dst_len) && (!u->tos || u->tos == (net_fl.tos & 0xFC)) &&
            (!u->proto || u->proto == net_fl.proto) && (!u->iif[0] || dev_is(net_fl.iif ? net_fl.iif : 1, u->iif)) &&
            (!u->oif[0] || (oif && dev_is(oif, u->oif))) &&
            (!u->sport[0] || (net_fl.sport >= u->sport[0] && net_fl.sport <= u->sport[1])) &&
            (!u->dport[0] || (net_fl.dport >= u->dport[0] && net_fl.dport <= u->dport[1])) &&
            (!u->has_uid || (net_fl.uid >= u->uid[0] && net_fl.uid <= u->uid[1]));
    return u->invert ? !m : m;
}

/* ... to change: its own from then on; 0: no memory */
static struct fib_rule *rules_own(int six)
{
    struct fib_rule **r = &net_nif()->rules[six != 0];
    if (!*r && (*r = kzalloc(RULE_MAX * sizeof **r)))
        memcpy(*r, six ? rules6_default : rules4_default, sizeof rules4_default);
    return *r;
}

/* a namespace gone: its routes and rules */
void fib_ns_gone(struct netif *f, struct ns *n)
{
    for (int i = 0; i < ROUTE_MAX; i++)
        if (routes[i].used && routes[i].net == n)
            routes[i].used = 0;
    kfree(f->rules[0]);
    kfree(f->rules[1]);
}

uint32_t net_tx_mark;                   /* the sending socket's SO_MARK, around ip_send */

static uint32_t plen_mask(int plen)
{
    return plen <= 0 ? 0 : plen >= 32 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> plen);
}

/* table t's best route to dst: plen of the match (-1: none), and what it says */
static int table_lookup(uint32_t t, uint32_t dst, struct fib_route *out)
{
    int best = -1, best_metric = 0;
    for (int i = 0; i < ROUTE_MAX; i++) {
        struct fib_route *r = &routes[i];
        if (!r->used || r->table != t || r->net != net_now() || (dst & plen_mask(r->plen)) != r->dst)
            continue;
        if (net_tx_opt.oif && r->type == RTN_UNICAST && r->oif != net_tx_opt.oif)
            continue;                   /* (a socket bound to another interface) */
        if (r->type == RTN_UNICAST && r->oif) {
            struct netdev *d = netdev_by_index(r->oif);
            if (!d || !d->up)
                continue;
        }
        if (r->plen > best || (r->plen == best && (int)r->metric < best_metric)) {
            best = r->plen;
            best_metric = (int)r->metric;
            *out = *r;
        }
    }
    if (t != T_MAIN)
        return best;
    for (int i = 0; i < NETDEV_MAX; i++) {     /* main: the subnets, then the default */
        struct netdev *d = &netdevs[i];
        if (net_tx_opt.oif && d->index != net_tx_opt.oif)
            continue;
        if (!d->up || !d->ip || !netdev_here(d))
            continue;
        for (const struct ip4a *a = d->a4; a; a = a->next) {
            int pl = ip4_plen(a->mask);
            if (!ip4_in(a, dst) || !ip4_routed(a) || (pl == best ? (int)a->metric >= best_metric : pl < best))
                continue;
            best = pl;
            best_metric = (int)a->metric;
            memset(out, 0, sizeof *out);
            out->type = RTN_UNICAST;
            out->oif = d->index;
            out->plen = (uint8_t)pl;
            out->prefsrc = a->ip;
        }
    }
    const struct netif *f = net_nif();
    struct netdev *g = netdev_by_index(f->gw_index);
    if (best < 0 && g && g->up && f->gw && (!net_tx_opt.oif || g->index == net_tx_opt.oif)) {
        best = 0;
        memset(out, 0, sizeof *out);
        out->type = RTN_UNICAST;
        out->oif = g->index;
        out->gw = f->gw;
    }
    return best;
}

struct netdev *fib_lookup(uint32_t dst, uint32_t *hop)
{
    uint8_t to[16] = { (uint8_t)(dst >> 24), (uint8_t)(dst >> 16), (uint8_t)(dst >> 8), (uint8_t)dst };
    net_route_src = 0;
    route_err = -ENETUNREACH;
    net_route_mtu = net_route_advmss = net_route_hops = 0;
    for (;;) {
        /* the rules by priority (an array kept sorted: fib_rule_add) */
        for (int i = 0; i < RULE_MAX; i++) {
            const struct fib_rule *u = fib_rule_at(i, 0);
            if (!u)
                break;
            if (!fib_rule_match(u, to, 0, net_tx_opt.oif))
                continue;
            if (u->action == FR_UNREACHABLE || u->action == FR_BLACKHOLE || u->action == FR_PROHIBIT) {
                route_err = u->action == FR_PROHIBIT ? -EACCES : u->action == FR_BLACKHOLE ? -EINVAL : -ENETUNREACH;
                return 0;
            }
            if (u->table == T_LOCAL)
                continue;               /* (ours: to_us decides, before a route is asked for) */
            struct fib_route r;
            int pl = table_lookup(u->table, dst, &r);
            if (pl < 0 || pl <= u->suppress_plen)
                continue;
            if (r.type == RTN_THROW)
                continue;
            if (r.type != RTN_UNICAST) {
                route_err = r.type == RTN_PROHIBIT ? -EACCES : r.type == RTN_BLACKHOLE ? -EINVAL : -EHOSTUNREACH;
                return 0;
            }
            struct netdev *d = netdev_by_index(r.oif);
            if (!d || !d->up)
                continue;
            *hop = r.gw ? r.gw : dst;
            net_route_src = r.prefsrc;
            net_route_mtu = r.mtu, net_route_advmss = r.advmss, net_route_hops = r.hops;
            return d;
        }
        /* bound to an interface no route goes by: as if dst were on its
           link (Linux's too) */
        struct netdev *own = net_tx_opt.oif ? netdev_by_index(net_tx_opt.oif) : 0;
        *hop = dst;
        return own && own->up ? own : 0;
    }
}

/* ---- routes ---- */

int fib_route_add(const struct fib_route *n, int replace, int excl)
{
    struct fib_route *free = 0;
    for (int i = 0; i < ROUTE_MAX; i++) {
        struct fib_route *r = &routes[i];
        if (!r->used) {
            if (!free)
                free = r;
            continue;
        }
        if (r->net == net_now() && r->table == n->table && r->plen == n->plen && r->dst == n->dst &&
            r->metric == n->metric) {
            if (excl || !replace)
                return -EEXIST;
            *r = *n;
            r->used = 1;
            r->net = net_now();
            return 0;
        }
    }
    if (!free)
        return -ENOSPC;
    *free = *n;
    free->used = 1;
    free->net = net_now();
    return 0;
}

int fib_route_del(const struct fib_route *n, int any_metric)
{
    for (int i = 0; i < ROUTE_MAX; i++) {
        struct fib_route *r = &routes[i];
        if (r->used && r->net == net_now() && r->table == n->table && r->plen == n->plen && r->dst == n->dst &&
            (any_metric || r->metric == n->metric) && (!n->oif || r->oif == n->oif) && (!n->gw || r->gw == n->gw) &&
            (!n->prefsrc || r->prefsrc == n->prefsrc) && (!n->nh_id || r->nh_id == n->nh_id) && (!n->protocol || r->protocol == n->protocol)) {
            r->used = 0;
            return 0;
        }
    }
    return -ESRCH;
}

const struct fib_route *fib_route_at(int i)
{
    return i >= 0 && i < ROUTE_MAX && routes[i].used && routes[i].net == net_now() ? &routes[i] : 0;
}

void fib_addr_gone(uint32_t ip)
{
    for (int i = 0; i < ROUTE_MAX; i++)
        if (routes[i].used && routes[i].net == net_now() && routes[i].prefsrc == ip)
            routes[i].used = 0;
}

int fib_nh_used(uint32_t id)
{
    for (int i = 0; i < ROUTE_MAX; i++)
        if (routes[i].used && routes[i].net == net_now() && routes[i].nh_id == id)
            return 1;
    return 0;
}

void fib_nh_changed(const struct nexthop *n, int gone)
{
    for (int i = 0; i < ROUTE_MAX; i++) {
        struct fib_route *r = &routes[i];
        if (!r->used || r->net != n->net || r->nh_id != n->id)
            continue;
        if (gone) {
            r->used = 0;
            continue;
        }
        r->gw = (uint32_t)n->gw[0] << 24 | (uint32_t)n->gw[1] << 16 | (uint32_t)n->gw[2] << 8 | n->gw[3];
        r->oif = n->oif;
        r->type = n->blackhole ? RTN_BLACKHOLE : RTN_UNICAST;
    }
}

/* an interface gone: its routes too, as Linux's */
void fib_dev_gone(int index)
{
    for (int i = 0; i < ROUTE_MAX; i++)
        if (routes[i].used && routes[i].oif == index)
            routes[i].used = 0;
}

/* ---- rules ---- */

/* the rest of what two rules ask of a packet is the same; given: only what
   n names is looked at (ip rule del) */
static int same_selectors(const struct fib_rule *u, const struct fib_rule *n, int given)
{
#define SAME(f, set) ((given && !(set)) || memcmp(&u->f, &n->f, sizeof u->f) == 0)
    return (given && !n->src_len ? 1 : u->src_len == n->src_len && memcmp(u->src, n->src, 16) == 0) &&
           (given && !n->dst_len ? 1 : u->dst_len == n->dst_len && memcmp(u->dst, n->dst, 16) == 0) &&
           SAME(tos, n->tos) && SAME(proto, n->proto) && SAME(iif, n->iif[0]) && SAME(oif, n->oif[0]) &&
           SAME(sport, n->sport[0]) && SAME(dport, n->dport[0]) && SAME(has_uid, n->has_uid) && SAME(uid, n->has_uid);
#undef SAME
}

int fib_rule_add(const struct fib_rule *n, int excl, int six)
{
    struct fib_rule *rules = rules_own(six);
    int at = -1;
    if (!rules)
        return -ENOMEM;
    for (int i = 0; i < RULE_MAX; i++) {
        struct fib_rule *u = &rules[i];
        if (!u->used) {
            if (at < 0)
                at = i;
            continue;
        }
        if (excl && u->prio == n->prio && u->table == n->table && u->action == n->action &&
            u->fwmark == n->fwmark && u->fwmask == n->fwmask && u->invert == n->invert &&
            u->suppress_plen == n->suppress_plen && u->protocol == n->protocol && u->src_len == n->src_len &&
            u->dst_len == n->dst_len && same_selectors(u, n, 0))
            return -EEXIST;
    }
    if (at < 0)
        return -ENOSPC;
    rules[at] = *n;
    rules[at].used = 1;
    /* kept in priority order, a new one after its equals (as Linux's) */
    for (int i = at; i > 0; i--) {
        if (rules[i - 1].used && rules[i - 1].prio <= rules[i].prio)
            break;
        struct fib_rule t = rules[i - 1];
        rules[i - 1] = rules[i];
        rules[i] = t;
    }
    for (int i = at; i + 1 < RULE_MAX; i++) {   /* (a hole before: closed up) */
        if (!rules[i].used && rules[i + 1].used) {
            rules[i] = rules[i + 1];
            rules[i + 1].used = 0;
        }
    }
    return 0;
}

/* the first rule that agrees with each field given (has: FRH_ bits) */
int fib_rule_del(const struct fib_rule *n, unsigned has, int six)
{
    struct fib_rule *rules = rules_own(six);
    if (!rules)
        return -ENOMEM;
    for (int i = 0; i < RULE_MAX; i++) {
        struct fib_rule *u = &rules[i];
        if (!u->used)
            continue;
        if ((has & FRH_PRIO) && u->prio != n->prio)
            continue;
        if ((has & FRH_TABLE) && u->table != n->table)
            continue;
        if ((has & FRH_MARK) && (u->fwmark != n->fwmark || u->fwmask != n->fwmask))
            continue;
        if ((has & FRH_ACTION) && u->action != n->action)
            continue;
        if ((has & FRH_SUPPRESS) && u->suppress_plen != n->suppress_plen)
            continue;
        if (u->invert != n->invert || (n->protocol && u->protocol != n->protocol) || !same_selectors(u, n, 1))
            continue;
        u->used = 0;
        for (int j = i; j + 1 < RULE_MAX; j++) {
            rules[j] = rules[j + 1];
            rules[j + 1].used = 0;
        }
        return 0;
    }
    return -ENOENT;
}

const struct fib_rule *fib_rule_at(int i, int six)
{
    const struct fib_rule *r = net_nif()->rules[six != 0];
    int n = r ? RULE_MAX : DEFAULTS;
    if (!r)
        r = six ? rules6_default : rules4_default;
    return i >= 0 && i < n && r[i].used ? &r[i] : 0;
}

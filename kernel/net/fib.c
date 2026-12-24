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
   by it once changed (netif.rules). There are no source or destination selectors in rules (an
   EOPNOTSUPP to add) and no multipath. */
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

static struct fib_route routes[ROUTE_MAX];
static const struct fib_rule rules4_default[RULE_MAX] = {
    { 1, 2, 0,     T_LOCAL,   FR_TO_TBL, 0, 0, 0, -1 },
    { 1, 2, 32766, T_MAIN,    FR_TO_TBL, 0, 0, 0, -1 },
    { 1, 2, 32767, T_DEFAULT, FR_TO_TBL, 0, 0, 0, -1 },
};
static const struct fib_rule rules6_default[RULE_MAX] = {     /* IPv6's (0165): Linux's two, local and main */
    { 1, 2, 0,     T_LOCAL,   FR_TO_TBL, 0, 0, 0, -1 },
    { 1, 2, 32766, T_MAIN,    FR_TO_TBL, 0, 0, 0, -1 },
};

/* the rules of the namespace at hand */
static const struct fib_rule *rules_of(int six)
{
    const struct fib_rule *r = net_nif()->rules[six != 0];
    return r ? r : six ? rules6_default : rules4_default;
}

/* ... to change: its own from then on; 0: no memory */
static struct fib_rule *rules_own(int six)
{
    struct fib_rule **r = &net_nif()->rules[six != 0];
    if (!*r && (*r = kmalloc(sizeof rules4_default)))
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

struct netdev *fib_lookup(uint32_t dst, uint32_t mark, uint32_t *hop)
{
    const struct fib_rule *rules = rules_of(0);
    net_route_src = 0;
    for (;;) {
        /* the rules by priority (an array kept sorted: fib_rule_add) */
        for (int i = 0; i < RULE_MAX; i++) {
            const struct fib_rule *u = &rules[i];
            if (!u->used)
                continue;
            int m = !u->fwmask || (mark & u->fwmask) == u->fwmark;
            if (u->invert)
                m = !m;
            if (!m)
                continue;
            if (u->action == FR_UNREACHABLE || u->action == FR_BLACKHOLE || u->action == FR_PROHIBIT)
                return 0;
            if (u->table == T_LOCAL)
                continue;               /* (ours: to_us decides, before a route is asked for) */
            struct fib_route r;
            int pl = table_lookup(u->table, dst, &r);
            if (pl < 0 || pl <= u->suppress_plen)
                continue;
            if (r.type == RTN_THROW)
                continue;
            if (r.type != RTN_UNICAST)
                return 0;               /* unreachable, blackhole, prohibit */
            struct netdev *d = netdev_by_index(r.oif);
            if (!d || !d->up)
                continue;
            *hop = r.gw ? r.gw : dst;
            net_route_src = r.prefsrc;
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
            (!n->prefsrc || r->prefsrc == n->prefsrc) && (!n->protocol || r->protocol == n->protocol)) {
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

/* an interface gone: its routes too, as Linux's */
void fib_dev_gone(int index)
{
    for (int i = 0; i < ROUTE_MAX; i++)
        if (routes[i].used && routes[i].oif == index)
            routes[i].used = 0;
}

/* ---- rules ---- */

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
            u->suppress_plen == n->suppress_plen && u->protocol == n->protocol)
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
        if (u->invert != n->invert || (n->protocol && u->protocol != n->protocol))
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
    const struct fib_rule *rules = rules_of(six);
    return i >= 0 && i < RULE_MAX && rules[i].used ? &rules[i] : 0;
}

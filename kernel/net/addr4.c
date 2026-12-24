/* Rainyday: the IPv4 addresses of an interface (ticket 0210): several, as
   Linux keeps them. The first of a subnet is primary, the next ones of the
   same subnet secondary; a primary that goes takes its secondaries with it,
   unless promote_secondaries is set (then the first of them takes its
   place). An address may name a peer (a point-to-point link): its subnet
   is the peer's then. Lifetimes run out here (DHCP's, given by the client).
   lo's 127.0.0.1/8 is a flag of the namespace's (netif.lo_addr), its other
   addresses a list like an interface's. d->ip is the first address, for
   those who want any one.

   All under the big lock, as the rest of the stack. */
#include <stdint.h>
#include "net.h"
#include "../proc.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"

#define ADDR4_MAX 256                   /* an interface's: every packet looks through them */

static uint64_t next_expiry;            /* when the first lifetime runs out (ticks); 0: none does */

struct ip4a **ip4_list(int index)
{
    if (index == 1)
        return &net_nif()->lo4;
    struct netdev *d = netdev_by_index(index);
    return d ? &d->a4 : 0;
}

int ip4_plen(uint32_t mask)
{
    int n = 0;
    for (; mask & 0x80000000u; mask <<= 1)
        n++;
    return n;
}

uint32_t ip4_mask(int plen)
{
    return plen <= 0 ? 0 : plen >= 32 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> plen);
}

int ip4_in(const struct ip4a *a, uint32_t dst)
{
    return ((a->peer ^ dst) & a->mask) == 0;
}

/* a gives its subnet a route: not one for this host alone, not asked to
   leave it out, and one a subnet */
int ip4_routed(const struct ip4a *a)
{
    return !a->secondary && !a->noprefix && !a->noroute && (a->mask != 0xFFFFFFFFu || a->peer != a->ip) && a->peer & a->mask;
}

/* d's address on the subnet dst is in, the longest prefix; 0: none */
const struct ip4a *ip4_subnet(const struct netdev *d, uint32_t dst)
{
    const struct ip4a *best = 0;
    for (const struct ip4a *a = d->a4; a; a = a->next)
        if (ip4_in(a, dst) && (!best || a->mask > best->mask))
            best = a;
    return best;
}

int ip4_has(const struct netdev *d, uint32_t ip)
{
    for (const struct ip4a *a = d->a4; a; a = a->next)
        if (a->ip == ip)
            return 1;
    return 0;
}

/* the primary of d's address ip's subnet: what a packet to ip from this
   host itself is sent from, as Linux */
uint32_t ip4_primary(const struct netdev *d, uint32_t ip)
{
    const struct ip4a *a = d->a4;
    while (a && a->ip != ip)
        a = a->next;
    for (const struct ip4a *p = d->a4; a && a->secondary && p; p = p->next)
        if (!p->secondary && p->mask == a->mask && ip4_in(p, a->peer))
            return p->ip;
    return ip;
}

/* dst is the broadcast address of one of d's subnets */
int ip4_bcast(const struct netdev *d, uint32_t dst)
{
    for (const struct ip4a *a = d->a4; a; a = a->next)
        if ((a->bcast && dst == a->bcast) || (a->mask < 0xFFFFFFFEu && dst == (a->peer | ~a->mask)))
            return 1;
    return 0;
}

/* ip is one of lo's own beside 127/8: the whole of a subnet given there,
   as Linux's local routes */
int ip4_lo_has(uint32_t ip)
{
    for (const struct ip4a *a = net_nif()->lo4; a; a = a->next)
        if (ip4_in(a, ip))
            return 1;
    return 0;
}

/* the source address toward hop out of d (Linux's inet_select_addr): on
   hop's subnet, or the first one good beyond the link, or any */
uint32_t ip4_src(const struct netdev *d, uint32_t hop)
{
    uint32_t any = 0;
    const struct ip4a *best = 0;
    for (const struct ip4a *a = d->a4; a; a = a->next) {
        if (a->secondary)
            continue;
        if (ip4_in(a, hop) && (!best || a->mask > best->mask))
            best = a;
        if (!any && a->scope == 0)
            any = a->ip;
    }
    return best ? best->ip : any ? any : d->ip;
}

/* the first address again, after a change */
static void first(int index)
{
    struct netdev *d = netdev_by_index(index);
    if (d)
        d->ip = d->a4 ? d->a4->ip : 0;
}

static void expiry_at(uint64_t t)
{
    if (t && (!next_expiry || t < next_expiry))
        next_expiry = t;
}

/* a into the list: a primary behind the last primary, a secondary at the end */
static void insert(struct ip4a **list, struct ip4a *a)
{
    while (*list && (a->secondary || !(*list)->secondary))
        list = &(*list)->next;
    a->next = *list;
    *list = a;
}

static void unlink_a(struct ip4a **list, struct ip4a *a)
{
    while (*list && *list != a)
        list = &(*list)->next;
    if (*list)
        *list = a->next;
}

static int same_subnet(const struct ip4a *a, const struct ip4a *b)
{
    return a->mask == b->mask && ip4_in(a, b->peer);
}

/* one address goes, told to those who listen */
static void drop(int index, struct ip4a **list, struct ip4a *a)
{
    unlink_a(list, a);
    first(index);
    nl_addr4_notice(index, a, 1);
    if (!net_is_ours(a->ip))
        fib_addr_gone(a->ip);           /* (routes that send from it) */
    kfree(a);
}

void ip4_del(int index, struct ip4a *a)
{
    struct ip4a **list = ip4_list(index), *heir = 0, *nx;
    if (!list)
        return;
    struct netdev *d = netdev_by_index(index);
    if (!a->secondary) {
        const int *pr = net_nif()->ip_promote;
        int own = d && d->conf[NC_PROMOTE] != 0xFF ? d->conf[NC_PROMOTE] : pr[1];
        for (struct ip4a *s = *list; s; s = nx) {
            nx = s->next;
            if (s == a || !s->secondary || !same_subnet(a, s))
                continue;
            if (!pr[0] && !own)
                drop(index, list, s);
            else if (!heir)
                heir = s;
        }
    }
    if (heir) {
        unlink_a(list, heir);
        heir->secondary = 0;
        insert(list, heir);
    }
    drop(index, list, a);
    if (heir)
        nl_addr4_notice(index, heir, 0);
}

void ip4_flush(int index)
{
    struct ip4a **list = ip4_list(index);
    while (list && *list)
        drop(index, list, *list);
}

/* n (a copy is kept) on interface index. excl: there already is EEXIST;
   else with replace its lifetimes, flags and metric become n's */
int ip4_add(int index, const struct ip4a *n, int excl, int replace)
{
    struct ip4a **list = ip4_list(index);
    if (!list)
        return -ENODEV;
    int secondary = 0, count = 0;
    /* the address the kernel gave itself at boot (net_init) goes with the
       first one given: it was only for want of one */
    if (*list && (*list)->boot) {
        if ((*list)->ip == n->ip && (*list)->mask == n->mask)
            excl = 0, replace = 1;
        else
            ip4_del(index, *list);
    }
    for (struct ip4a *a = *list; a; a = a->next, count++) {
        if (!same_subnet(a, n))
            continue;
        if (a->ip == n->ip) {
            if (excl || !replace)
                return -EEXIST;
            a->valid = n->valid;
            a->pref = n->pref;
            a->noprefix = n->noprefix;
            a->noroute = a->boot = 0;
            a->metric = n->metric;
            a->proto = n->proto;
            expiry_at(a->valid);
            nl_addr4_notice(index, a, 0);
            return 0;
        }
        if (a->scope != n->scope)
            return -EINVAL;
        secondary = 1;
    }
    if (count >= ADDR4_MAX)
        return -ENOBUFS;
    struct ip4a *a = kmalloc(sizeof *a);
    if (!a)
        return -ENOBUFS;
    *a = *n;
    a->secondary = (uint8_t)secondary;
    insert(list, a);
    first(index);
    expiry_at(a->valid);
    nl_addr4_notice(index, a, 0);
    return 0;
}

/* an interface renamed: its labels NAME:x too, as Linux */
void ip4_renamed(struct netdev *d)
{
    for (struct ip4a *a = d->a4; a; a = a->next) {
        const char *c = a->label;
        while (*c && *c != ':')
            c++;
        char tail[16];
        memcpy(tail, a->label, sizeof tail);
        size_t at = (size_t)(c - a->label), n = strlen(d->name), t = *c ? strlen(c) : 0;
        if (!a->label[0])
            continue;
        memset(a->label, 0, sizeof a->label);
        if (n + t < sizeof a->label) {          /* (no room: the interface's name) */
            memcpy(a->label, d->name, n);
            memcpy(a->label + n, tail + at, t);
        }
    }
}

/* every tick: the lifetimes that ran out */
void ip4_timer(void)
{
    if (!next_expiry || ticks < next_expiry)
        return;
    next_expiry = 0;
    struct ns *was = net_ctx;
    for (int i = 0; i < NETDEV_MAX; i++) {
        struct netdev *d = &netdevs[i];
        if (!d->used)
            continue;
        net_ctx = d->net;
    again:
        for (struct ip4a *a = d->a4; a; a = a->next)
            if (a->valid && a->valid <= ticks) {
                ip4_del(d->index, a);
                goto again;             /* (others may have gone with it) */
            }
        for (struct ip4a *a = d->a4; a; a = a->next)
            expiry_at(a->valid);
    }
    net_ctx = was;
}

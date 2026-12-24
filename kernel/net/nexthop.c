/* Rainyday: nexthop objects (`ip nexthop`): a gateway and its interface, or
   a blackhole, with a number that routes name instead (RTA_NH_ID;
   systemd-networkd makes one for each IPv6 router). A route keeps a copy of
   what its nexthop says; the nexthop replaced, the routes follow; deleted,
   or its interface down or gone, they go with it, as Linux. Groups
   (several gateways for one route) are refused: there is no multipath. */
#include <stdint.h>
#include "net.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"

#define NH_MAX 1024                     /* a namespace's */

static struct nexthop *all;             /* every namespace's, by number */

struct nexthop *nh_find(uint32_t id)
{
    for (struct nexthop *n = all; n; n = n->next)
        if (n->id == id && n->net == net_now())
            return n;
    return 0;
}

/* the first one after number id (0: the first); 0: no more */
struct nexthop *nh_after(uint32_t id)
{
    for (struct nexthop *n = all; n; n = n->next)
        if (n->id > id && n->net == net_now())
            return n;
    return 0;
}

int nh_set(struct nexthop *u, int create, int excl, int replace)
{
    if (!u->id)                         /* the lowest number free */
        for (u->id = 1; nh_find(u->id); u->id++)
            ;
    struct nexthop *n = nh_find(u->id);
    if (n) {
        if (excl || !replace)
            return -EEXIST;
        if (n->family != u->family && (fib_nh_used(n->id) || ip6_nh_used(n->id)))
            return -EINVAL;
        u->next = n->next;
        u->net = n->net;
        *n = *u;
        fib_nh_changed(n, 0);
        ip6_nh_changed(n, 0);
        return 0;
    }
    if (!create)
        return -ENOENT;
    int count = 0;
    for (n = all; n; n = n->next)
        count += n->net == net_now();
    if (count >= NH_MAX)
        return -ENOSPC;
    n = kmalloc(sizeof *n);
    if (!n)
        return -ENOMEM;
    *n = *u;
    n->net = net_now();
    struct nexthop **p = &all;
    while (*p && (*p)->id < n->id)
        p = &(*p)->next;
    n->next = *p;
    *p = n;
    return 0;
}

void nh_del(struct nexthop *n)
{
    for (struct nexthop **p = &all; *p; p = &(*p)->next)
        if (*p == n) {
            *p = n->next;
            break;
        }
    fib_nh_changed(n, 1);
    ip6_nh_changed(n, 1);
    nl_nexthop_notice(n, 1);
    kfree(n);
}

/* an interface down or gone (its namespace at hand) */
void nh_dev_gone(int index)
{
    for (struct nexthop *n = all, *nx; n; n = nx) {
        nx = n->next;
        if (n->net == net_now() && n->oif == index)
            nh_del(n);
    }
}

void nh_ns_gone(struct ns *net)
{
    for (struct nexthop **p = &all, *n; (n = *p);) {
        if (n->net != net) {
            p = &n->next;
            continue;
        }
        *p = n->next;
        kfree(n);
    }
}

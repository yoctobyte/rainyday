/* Virtual Ethernet pairs (ip link add A type veth peer name B; ticket
   0191): two interfaces, each the other's wire. A frame sent out of one is
   received by the other, in whichever network namespace that is: how a
   container's namespace is joined to a bridge in the first.

   A frame crosses by the loop queue (net_dev_queue), not inside its
   sender: an answer would otherwise nest in what it answers. A full queue
   drops, as a full transmit queue does. The link is up while both ends
   are (Linux's carrier). Either end deleted, or its namespace gone, takes
   both. */
#include <stdint.h>
#include "net.h"
#include "../fs.h"
#include "../ns.h"
#include "../errno.h"
#include "../random.h"
#include "../lib/string.h"

static int veth_send(struct netdev *d, const void *frame, size_t len)
{
    struct netdev *p = d->priv;
    if (!p || !p->up || len > eth_max(frame, NETDEV_MTU(p)) || net_dev_queue(p, frame, len) < 0) {
        d->tx_dropped++;
        return 0;                       /* (dropped, as Linux's: the sender is not told) */
    }
    d->tx_packets++;
    d->tx_bytes += len;
    return 0;
}

static int veth_set_mac(struct netdev *d, const uint8_t *mac)
{
    (void)d, (void)mac;                 /* (nothing below to tell) */
    return 0;
}

/* one end went up or down: the link, seen from both */
void veth_link(struct netdev *d)
{
    struct netdev *p = d->priv;
    int was = p->nocarrier;
    d->nocarrier = !p->up;
    p->nocarrier = !d->up;
    if (p->nocarrier != was) {
        if (p->up)
            nl_link_notice(p, 0);
        vlan_link(p, 0);                /* (its VLANs' link too) */
    }
}

static struct netdev *end_new(struct ns *net, const char *want, int *err)
{
    char name[16];
    struct ns *was = net_ctx;
    net_ctx = net;
    *err = netdev_name(want && *want ? want : "veth%d", name);
    if (!*err && (strcmp(name, "lo") == 0 || netdev_by_name(name)))
        *err = -EEXIST;
    net_ctx = was;
    if (*err)
        return 0;
    struct netdev *d = netdev_new_in(net, "veth");
    if (!d) {
        *err = -ENOSPC;
        return 0;
    }
    memcpy(d->name, name, sizeof d->name);
    random_bytes(d->mac, 6);
    d->mac[0] = (uint8_t)((d->mac[0] & 0xFE) | 0x02);  /* unicast, locally administered */
    d->veth = 1;
    d->nocarrier = 1;                   /* (both down) */
    d->send = veth_send;
    d->set_mac = veth_set_mac;
    return d;
}

int veth_add(struct ns *net, const char *name, struct ns *pnet, const char *pname, struct netdev **out)
{
    int err;
    struct netdev *p = end_new(pnet, pname, &err);      /* (the peer first, as Linux) */
    if (!p)
        return err;
    struct netdev *d = end_new(net, name, &err);
    if (!d) {
        netdev_free(p);
        return err;
    }
    d->priv = p;
    p->priv = d;
    sysfs_net_add(p);
    sysfs_net_add(d);
    *out = d;
    return 0;
}

int veth_del(struct netdev *d)
{
    struct netdev *p = d->priv;
    nl_link_notice(p, 1);
    nl_link_notice(d, 1);
    sysfs_net_remove(p);
    sysfs_net_remove(d);
    netdev_free(p);
    netdev_free(d);
    return 0;
}

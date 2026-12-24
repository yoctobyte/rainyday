/* Rainyday: interfaces without a card of their own beside veth, TUN and
   bridges: `ip link add X type dummy` (what is sent is counted and
   dropped; an address that is always there) and `ip link add link D name X
   type vlan id N` (802.1Q or 802.1ad: a frame out of X goes out of D with
   the tag, one in by D with that tag comes in by X, without it).

   A VLAN is up only while D is, goes down with it, up with it, and is
   deleted with it; its link is D's. Refused: a VLAN on a VLAN, priority
   maps, GVRP/MVRP, loose binding. */
#include <stdint.h>
#include "net.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../random.h"
#include "../fs.h"
#include "../ns.h"
#include "../lib/string.h"

static struct netdev *lower_of(const struct netdev *d) { return netdev_any(d->lower); }

static int any_mac(struct netdev *d, const uint8_t *mac)
{
    (void)d, (void)mac;                 /* (nothing below filters: cards take every frame) */
    return 0;
}

static int dummy_send(struct netdev *d, const void *frame, size_t len)
{
    (void)frame;
    d->tx_packets++;
    d->tx_bytes += len;
    return 0;
}

static int vlan_send(struct netdev *d, const void *frame, size_t len)
{
    struct netdev *r = lower_of(d);
    uint8_t *f = r && r->up && len >= ETH_HLEN ? kmalloc(len + VLAN_HLEN) : 0;
    if (!f) {
        d->tx_dropped++;
        return 0;
    }
    memcpy(f, frame, 12);
    f[12] = (uint8_t)(d->vlan_proto >> 8), f[13] = (uint8_t)d->vlan_proto;
    f[14] = (uint8_t)(d->vlan >> 8), f[15] = (uint8_t)d->vlan;
    memcpy(f + 16, (const uint8_t *)frame + 12, len - 12);
    if (eth_output(r, f, len + VLAN_HLEN) < 0) {
        d->tx_dropped++;
    } else {
        d->tx_packets++;
        d->tx_bytes += len;
    }
    kfree(f);
    return 0;
}

static struct netdev *vlan_find(int lower, int proto, int id)
{
    for (int i = 0; i < NETDEV_MAX; i++)
        if (netdevs[i].used && netdevs[i].vlan_proto == proto && netdevs[i].lower == lower && netdevs[i].vlan == id)
            return &netdevs[i];
    return 0;
}

/* a tagged frame in by d: 1: one of its VLANs' (taken); 0: not */
int vlan_rx(struct netdev *d, const uint8_t *frame, size_t len)
{
    if (len < ETH_HLEN + VLAN_HLEN)
        return 0;
    int proto = frame[12] << 8 | frame[13], id = (frame[14] & 15) << 8 | frame[15];
    struct netdev *v = vlan_find(d->index, proto, id);
    if (!v && id)
        return 0;
    if (!v && d->master)
        return 0;                       /* (a priority tag through a bridge: whole) */
    if (v && !v->up) {
        v->rx_dropped++;
        return 1;
    }
    uint8_t *f = kmalloc(len - VLAN_HLEN);
    if (!f)
        return 1;
    memcpy(f, frame, 12);
    memcpy(f + 12, frame + 16, len - 16);
    int inner = f[12] << 8 | f[13];
    if (v)
        net_rx(v, f, len - VLAN_HLEN);
    else if (inner != 0x8100 && inner != 0x88A8)
        net_rx_frame(d, f, len - VLAN_HLEN);    /* (VLAN 0: a priority alone, d's own) */
    kfree(f);
    return 1;
}

/* d went up or down, or its link did: its VLANs with it */
void vlan_link(struct netdev *d, int updown)
{
    for (int i = 0; i < NETDEV_MAX; i++) {
        struct netdev *v = &netdevs[i];
        if (!v->used || !v->vlan_proto || v->lower != d->index)
            continue;
        int was = v->nocarrier, up = v->up;
        v->nocarrier = !d->up || d->nocarrier;
        if (updown && v->up != d->up)
            netdev_set_up(v, d->up);
        if (v->up != up || v->nocarrier != was)
            nl_link_notice(v, 0);
    }
}

/* d's address is mac now: the VLANs that had d's follow (was: before) */
void vlan_mac(struct netdev *d, const uint8_t *was)
{
    for (int i = 0; i < NETDEV_MAX; i++)
        if (netdevs[i].used && netdevs[i].vlan_proto && netdevs[i].lower == d->index && memcmp(netdevs[i].mac, was, 6) == 0)
            memcpy(netdevs[i].mac, d->mac, 6);
}

int vdev_del(struct netdev *d)
{
    nl_link_notice(d, 1);
    sysfs_net_remove(d);
    netdev_free(d);
    return 0;
}

/* d is going for good: its VLANs, in whichever namespace, before it */
void vlan_lower_gone(struct netdev *d)
{
    for (int i = 0; i < NETDEV_MAX; i++)
        if (netdevs[i].used && netdevs[i].vlan_proto && netdevs[i].lower == d->index)
            vdev_del(&netdevs[i]);
}

/* want: its name, or 0 (one is chosen), in the namespace at hand; lower: a VLAN on it, 0: a dummy */
int vdev_add(const char *want, struct netdev *lower, int proto, int id, struct netdev **out)
{
    char name[16];
    if (lower && (lower->l3 || lower->noarp))
        return -EOPNOTSUPP;
    if (lower && lower->vlan_proto)
        return -EOPNOTSUPP;
    if (lower && vlan_find(lower->index, proto, id))
        return -EEXIST;
    int err = netdev_name(want && *want ? want : lower ? "vlan%d" : "dummy%d", name);
    if (err)
        return err;
    if (strcmp(name, "lo") == 0 || netdev_by_name(name))
        return -EEXIST;
    struct netdev *d = netdev_new_in(net_now(), lower ? "vlan" : "dummy");
    if (!d)
        return -ENOSPC;
    memcpy(d->name, name, sizeof d->name);
    d->set_mac = any_mac;
    if (lower) {
        memcpy(d->mac, lower->mac, 6);
        d->mtu = NETDEV_MTU(lower);
        d->lower = lower->index;
        d->vlan_proto = proto;
        d->vlan = id;
        d->nocarrier = !lower->up || lower->nocarrier;
        d->send = vlan_send;
    } else {
        random_bytes(d->mac, 6);
        d->mac[0] = (uint8_t)((d->mac[0] & 0xFE) | 0x02);  /* unicast, locally administered */
        d->noarp = d->dummy = 1;
        d->send = dummy_send;
    }
    sysfs_net_add(d);
    *out = d;
    return 0;
}

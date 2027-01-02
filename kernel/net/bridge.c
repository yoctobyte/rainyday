/* Ethernet bridges (ticket 0166: libvirt's virbr0): ip link add NAME type
   bridge, ip link set PORT master NAME / nomaster, ip link del NAME, and
   brctl's ioctls (net/netlink.c).

   A bridge is an interface of its own (an address, routes, the host's
   side) whose frames go out by its ports; a port is any Ethernet interface
   (a TAP, a card) and its frames are the bridge's: none reaches the port's
   own stack. A frame in by a port: its source learned (that MAC is behind
   that port, 300 s), then to the bridge itself (to the bridge's MAC or a
   port's, or a group address), to the port its destination was learned
   behind, or out by every other port (a group address, or not learned).
   Nothing goes back out the port it came in by; the IEEE link-local
   groups (01:80:c2:00:00:0X: STP, LACP, 802.1X) are never forwarded.
   A port or a bridge down: nothing in or out by it.

   Not here: STP (a bridge's stp_state is taken, as libvirt's networks need,
   with a line in the log: a loop of bridges is the admin's to avoid), VLAN filtering, the bridge's
   netfilter family, IGMP snooping (groups flood), a bridge a port of a
   bridge. The bridge's MAC is random until it has ports, then the lowest
   of theirs unless one was set, as Linux. */

#include <stdint.h>
#include <stddef.h>
#include "net.h"
#include "../fs.h"
#include "../proc.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../random.h"
#include "../lib/string.h"

#define FDB_MAX 128
#define FDB_AGE (300 * HZ)

static struct {
    int br, port;                       /* indexes; br 0: free */
    uint8_t mac[6];
    uint64_t seen;
} fdb[FDB_MAX];

struct br {
    int mac_set;                        /* its MAC given (ip link set .. address): kept */
    uint64_t attr[BR_ATTRS];            /* its /sys/class/net/NAME/bridge/ files' values */
};

const char *const br_attr_names[BR_ATTRS] = {
    "forward_delay", "hello_time", "max_age", "ageing_time", "stp_state", "priority",
    "vlan_filtering", "multicast_snooping", "group_fwd_mask", "nf_call_iptables",
};
static const uint64_t attr_default[BR_ATTRS] = { 1500, 200, 2000, 30000, 0, 32768, 0, 1, 0, 0 };

/* a bridge's setting (sysfs: libvirt sets forward_delay and stp_state
   there); kept and told back, none acted on (no STP): one that would
   change what is forwarded is refused, STP alone taken and logged */
int br_attr_ok(int which, uint64_t v)
{
    if (!v || which < 4 || which == 5 || which == 7)
        return 0;
    if (which != 4)
        return -EOPNOTSUPP;             /* (vlan_filtering, group_fwd_mask, nf_call_iptables) */
    kprintf("rainyday: bridge: stp_state 1 taken, but there is no STP here: no loops between bridges, please\n");
    return 0;
}

uint64_t *br_attr(int index, int which)
{
    struct netdev *d = netdev_by_index(index);
    if (!d || !d->bridge || !d->priv || which < 0 || which >= BR_ATTRS)
        return 0;
    return &((struct br *)d->priv)->attr[which];
}

static int is_group(const uint8_t *m) { return m[0] & 1; }

static int link_local_group(const uint8_t *m)
{
    static const uint8_t g[5] = { 0x01, 0x80, 0xC2, 0x00, 0x00 };
    return memcmp(m, g, 5) == 0 && (m[5] & 0xF0) == 0;
}

static int fdb_port(int br, const uint8_t *mac)
{
    for (int i = 0; i < FDB_MAX; i++)
        if (fdb[i].br == br && memcmp(fdb[i].mac, mac, 6) == 0)
            return fdb[i].port;
    return 0;
}

static void fdb_learn(int br, int port, const uint8_t *mac)
{
    if (is_group(mac))
        return;
    int free = -1, old = 0;
    for (int i = 0; i < FDB_MAX; i++) {
        if (fdb[i].br == br && memcmp(fdb[i].mac, mac, 6) == 0) {
            fdb[i].port = port;         /* (moved: the new port) */
            fdb[i].seen = ticks;
            return;
        }
        if (!fdb[i].br && free < 0)
            free = i;
        if (fdb[i].seen < fdb[old].seen)
            old = i;
    }
    int i = free >= 0 ? free : old;     /* (full: the stalest goes) */
    fdb[i].br = br;
    fdb[i].port = port;
    memcpy(fdb[i].mac, mac, 6);
    fdb[i].seen = ticks;
}

static void fdb_forget(int index)
{
    for (int i = 0; i < FDB_MAX; i++)
        if (fdb[i].br == index || fdb[i].port == index)
            memset(&fdb[i], 0, sizeof fdb[i]);
}

void br_timer(void)
{
    static uint64_t last;
    if (ticks - last < HZ)
        return;                         /* (FDB_AGE is minutes: once a second is enough; by the time
                                           since: ticks may go on by many at once, after an idle halt) */
    last = ticks;
    for (int i = 0; i < FDB_MAX; i++)
        if (fdb[i].br && ticks - fdb[i].seen > FDB_AGE)
            memset(&fdb[i], 0, sizeof fdb[i]);
}

static int port_ok(const struct netdev *p)
{
    return p && p->up && !p->nocarrier;
}

/* out by port p, if it can */
static void out(struct netdev *p, const uint8_t *frame, size_t len)
{
    if (port_ok(p) && len <= eth_max(frame, NETDEV_MTU(p)))
        eth_output(p, frame, len);
    else if (p)
        p->tx_dropped++;
}

/* out by every port of br but skip */
static void flood(struct netdev *br, const struct netdev *skip, const uint8_t *frame, size_t len)
{
    for (int i = 0; i < NETDEV_MAX; i++) {
        struct netdev *p = &netdevs[i];
        if (p->used && p->master == br->index && p != skip && p->up && !p->nocarrier)
            out(p, frame, len);
    }
}

/* the stack's frame out of the bridge */
static int br_send(struct netdev *br, const void *f, size_t len)
{
    const uint8_t *frame = f;
    br->tx_packets++;
    br->tx_bytes += len;
    int to = is_group(frame) ? 0 : fdb_port(br->index, frame);
    struct netdev *p = to ? netdev_by_index(to) : 0;
    if (p && p->master == br->index)
        out(p, frame, len);
    else
        flood(br, 0, frame, len);
    return 0;
}

static int br_set_mac(struct netdev *br, const uint8_t *mac)
{
    (void)mac;
    ((struct br *)br->priv)->mac_set = 1;
    return 0;
}

/* the lowest MAC of its ports, unless one was given */
static void pick_mac(struct netdev *br)
{
    if (((struct br *)br->priv)->mac_set)
        return;
    const uint8_t *low = 0;
    for (int i = 0; i < NETDEV_MAX; i++) {
        struct netdev *p = &netdevs[i];
        if (p->used && p->master == br->index && (!low || memcmp(p->mac, low, 6) < 0))
            low = p->mac;
    }
    if (low)
        memcpy(br->mac, low, 6);
}

void br_rx(struct netdev *port, const uint8_t *frame, size_t len)
{
    struct netdev *br = netdev_by_index(port->master);
    if (!br || !br->up || !port->up) {
        port->rx_dropped++;
        return;
    }
    const uint8_t *dst = frame, *src = frame + 6;
    fdb_learn(br->index, port->index, src);
    if (is_group(dst)) {
        if (!link_local_group(dst))
            flood(br, port, frame, len);
        net_rx(br, frame, len);
        return;
    }
    if (memcmp(dst, br->mac, 6) == 0) {
        net_rx(br, frame, len);
        return;
    }
    for (int i = 0; i < NETDEV_MAX; i++)        /* (a port's own MAC: the bridge's, as Linux's local entries) */
        if (netdevs[i].used && netdevs[i].master == br->index && memcmp(dst, netdevs[i].mac, 6) == 0) {
            net_rx(br, frame, len);
            return;
        }
    int to = fdb_port(br->index, dst);
    struct netdev *p = to ? netdev_by_index(to) : 0;
    if (p == port)
        return;                         /* (it is on the side it came from) */
    if (p && p->master == br->index)
        out(p, frame, len);
    else
        flood(br, port, frame, len);
}

int br_add(const char *want, struct netdev **res)
{
    char name[16];
    int err = netdev_name(want, name);
    if (err)
        return err;
    if (strcmp(name, "lo") == 0 || netdev_by_name(name))
        return -EEXIST;
    struct br *b = kmalloc(sizeof *b);
    if (!b)
        return -ENOMEM;
    memset(b, 0, sizeof *b);
    memcpy(b->attr, attr_default, sizeof b->attr);
    struct netdev *d = netdev_new_in(net_now(), "br");
    if (!d) {
        kfree(b);
        return -ENOSPC;
    }
    memcpy(d->name, name, sizeof d->name);
    random_bytes(d->mac, 6);
    d->mac[0] = (uint8_t)((d->mac[0] & 0xFE) | 0x02);  /* unicast, locally administered */
    d->bridge = 1;
    d->send = br_send;
    d->set_mac = br_set_mac;
    d->priv = b;
    sysfs_net_add(d);
    if (res)
        *res = d;
    return 0;
}

int br_enslave(struct netdev *br, struct netdev *p)
{
    if (!br->bridge)
        return -EOPNOTSUPP;
    if (p == br || p->bridge || (p->vlan_proto && p->lower == br->index))
        return -ELOOP;
    if (p->l3)
        return -EINVAL;                 /* (no link layer: a TUN) */
    if (p->master == br->index)
        return 0;
    if (p->master)
        return -EBUSY;
    p->master = br->index;
    pick_mac(br);
    return 0;
}

int br_release(struct netdev *p)
{
    struct netdev *br = netdev_by_index(p->master);
    if (!p->master)
        return 0;
    p->master = 0;
    for (int i = 0; i < FDB_MAX; i++)
        if (fdb[i].port == p->index)
            memset(&fdb[i], 0, sizeof fdb[i]);
    if (br)
        pick_mac(br);
    return 0;
}

void br_dev_gone(struct netdev *d)
{
    if (d->master)
        br_release(d);
    if (d->bridge) {
        for (int i = 0; i < NETDEV_MAX; i++)
            if (netdevs[i].used && netdevs[i].master == d->index)
                netdevs[i].master = 0;
        fdb_forget(d->index);
        kfree(d->priv);
        d->priv = 0;
    }
}

int br_del(struct netdev *br)
{
    if (!br->bridge)
        return -EOPNOTSUPP;
    sysfs_net_remove(br);
    netdev_free(br);                    /* (its ports let go there) */
    return 0;
}

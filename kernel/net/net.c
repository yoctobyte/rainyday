/* Rainyday: Ethernet, ARP, IPv4 and ICMP echo. */
#include <stdint.h>
#include "net.h"
#include "socket.h"
#include "../bpfdev.h"
#include "../proc.h"
#include "../kprintf.h"
#include "../errno.h"
#include "../random.h"
#include "../lib/string.h"
#include "../kmalloc.h"
#include "../ns.h"
#include "nft.h"

struct netif netif = NETIF_DEFAULTS;

/* ---- network namespaces ----
   A packet carries no namespace: the work at hand does. net_ctx is the
   namespace of the packet being received (a device's: the first; the
   loopback's: the one it was sent in) or of the socket sending; with
   none set, that of the socket the syscall is using (net_use), else the
   calling process's. Each device is in one namespace (netdev.net), the
   first or the one it was moved to or made in, and lookups by name, index
   or address see only those of the namespace at hand; so are its sockets,
   ports, abstract names, routes, rules, filter and settings its own
   (struct netif; tables shared by all have the namespace in each entry).
   A new one has its loopback alone. Every way in sets net_ctx: a frame's
   to its device's namespace, a timer's to that of what it looks at. */
struct ns *net_ctx;

struct ns *net_now(void)
{
    if (net_ctx)
        return net_ctx;
    if (current && current->net_use)    /* (a socket acts in its own namespace, whoever uses it) */
        return current->net_use;
    return current ? ns_of(current, NS_NET) : net_first();
}

int net_in_first(void)
{
    return net_now() == net_first();
}

struct netif *net_nif_of(struct ns *n)
{
    return n == net_first() || !n->net.nif ? &netif : n->net.nif;
}

struct netif *net_nif(void)
{
    return net_nif_of(net_now());
}

int netdev_here(const struct netdev *d)
{
    return d->used && d->net == net_now();
}

/* the loopback's state, the namespace's at hand */
int *lo_up_of(struct ns *n)
{
    return &net_nif_of(n)->lo_up;
}

int *lo_addr_of(struct ns *n)
{
    return &net_nif_of(n)->lo_addr;
}
struct netdev netdevs[NETDEV_MAX];

static const uint8_t broadcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

/* ---- interfaces ---- */

static void conf_init(struct netdev *d)
{
    memset(d->conf, 0, sizeof d->conf);
    d->conf[NC_RP_FILTER] = d->conf[NC_PROMOTE] = 0xFF;
    d->conf[NC_ACCEPT_RA] = d->conf[NC_AUTOCONF] = d->conf[NC_ACCEPT_DAD] = 1;
    d->conf[NC_HOP_LIMIT] = (uint8_t)net_nif_of(d->net)->hlim6[1];
    d->conf[NC_ADDR_GEN] = (uint8_t)net_nif_of(d->net)->addr_gen6;
}

struct netdev *netdev_new_in(struct ns *net, const char *prefix)
{
    size_t pl = strlen(prefix);
    if (pl > 10)
        return 0;
    for (int i = 0; i < NETDEV_MAX; i++) {
        if (netdevs[i].used)
            continue;
        int num = 0;                    /* the lowest number of that prefix not in use */
        for (int again = 1; again;) {
            again = 0;
            for (int k = 0; k < NETDEV_MAX; k++) {
                char want[16];
                ksnprintf(want, sizeof want, "%s%d", prefix, num);
                if (netdevs[k].used && netdevs[k].net == net && strcmp(netdevs[k].name, want) == 0) {
                    num++;
                    again = 1;
                }
            }
        }
        struct netdev *d = &netdevs[i];
        memset(d, 0, sizeof *d);
        d->used = 1;
        d->net = net;
        conf_init(d);
        d->index = NETDEV_INDEX0 + i;
        ksnprintf(d->name, sizeof d->name, "%s%d", prefix, num);
        return d;
    }
    return 0;
}

struct netdev *netdev_new(const char *prefix)
{
    return netdev_new_in(net_first(), prefix);
}

int netdev_name(const char *want, char out[16])
{
    size_t n = strlen(want);
    if (n == 0 || n > 15 || strcmp(want, ".") == 0 || strcmp(want, "..") == 0)
        return -EINVAL;
    int pct = n >= 2 && want[n - 2] == '%' && want[n - 1] == 'd';
    for (size_t i = 0; i < n; i++)
        if (want[i] == '/' || want[i] == ':' || want[i] == ' ' || want[i] == '\t' ||
            want[i] == '\n' || (want[i] == '%' && !(pct && i == n - 2)))
            return -EINVAL;
    memset(out, 0, 16);                 /* (all 16 are copied, compared by nft's iifname and oifname, told by TUNGETIFF) */
    if (!pct) {
        memcpy(out, want, n + 1);
        return 0;
    }
    char prefix[16];
    memcpy(prefix, want, n - 2);
    prefix[n - 2] = 0;
    for (int num = 0; num <= NETDEV_MAX; num++) {
        if (ksnprintf(out, 16, "%s%d", prefix, num) > 15)
            return -EINVAL;
        if (!netdev_by_name(out) && strcmp(out, "lo") != 0)
            return 0;
    }
    return -ENFILE;
}

static void forget_dev(int index);
static void arp_flush(int index);

/* out of its namespace: its bridge, routes, addresses, neighbours and the
   frames waiting for it let go */
static void netdev_leave(struct netdev *d)
{
    struct ns *was = net_ctx;
    net_ctx = d->net;
    br_dev_gone(d);                     /* (out of its bridge; a bridge's ports let go) */
    nh_dev_gone(d->index);
    fib_dev_gone(d->index);             /* (its routes go with it) */
    struct netif *f = net_nif();
    if (f->gw_index == d->index) {
        f->gw = 0;
        f->gw_index = 0;
    }
    forget_dev(d->index);
    ip4_flush(d->index);
    net_ctx = was;
}

void netdev_free(struct netdev *d)
{
    vlan_lower_gone(d);
    netdev_leave(d);
    memset(d, 0, sizeof *d);
}

int netdev_move(struct netdev *d, struct ns *to, const char *name, int any)
{
    char nm[16], want[16];
    if (d->net == to)
        return 0;
    memcpy(want, name && *name ? name : d->name, 15);
    want[15] = 0;
    struct ns *was = net_ctx;
    net_ctx = to;
    int err = netdev_name(want, nm);
    if (!err && (strcmp(nm, "lo") == 0 || (netdev_by_name(nm) && netdev_by_name(nm) != d)))
        err = any ? netdev_name("dev%d", nm) : -EEXIST;
    net_ctx = was;
    if (err)
        return err;
    if (d->bridge)
        return -EINVAL;                 /* (a bridge stays where it was made, as Linux's) */
    netdev_set_up(d, 0);
    sysfs_net_remove(d);                /* (/sys shows the first namespace's alone) */
    netdev_leave(d);
    d->net = to;
    conf_init(d);                       /* (its settings anew, as Linux) */
    memcpy(d->name, nm, sizeof d->name);
    sysfs_net_add(d);
    return 0;
}

void netdev_set_up(struct netdev *d, int up)
{
    int was = d->up;
    d->up = up != 0;
    if (d->veth)
        veth_link(d);
    if (!up && was) {
        struct ns *ctx = net_ctx;
        net_ctx = d->net;
        nh_dev_gone(d->index);          /* (and the routes by them) */
        arp_flush(d->index);
        ip6_neigh_flush(d->index);
        net_ctx = ctx;
    }
    if (d->up != was)
        vlan_link(d, 1);
    if (up && !was) {
        for (struct ip4a *a = d->a4; a; a = a->next)
            a->noroute = 0;             /* (the subnets' routes are there again, as Linux) */
        net_arp_notify(d);
    }
}

int netdev_operstate(const struct netdev *d)
{
    if (!d->up)
        return 2;
    if (!d->nocarrier)
        return 6;
    /* (Linux's default_operstate: below is a device of the same namespace, itself without a link) */
    const struct netdev *b = d->veth ? d->priv : d->lower ? netdev_any(d->lower) : 0;
    return b && b->net == d->net && (!b->up || b->nocarrier) ? 3 : 2;
}

struct netdev *netdev_any(int index)
{
    int i = index - NETDEV_INDEX0;
    return i >= 0 && i < NETDEV_MAX && netdevs[i].used ? &netdevs[i] : 0;
}

struct netdev *netdev_by_index(int index)
{
    struct netdev *d = netdev_any(index);
    return d && netdev_here(d) ? d : 0;
}

struct netdev *netdev_by_name(const char *name)
{
    for (int i = 0; i < NETDEV_MAX; i++)
        if (netdev_here(&netdevs[i]) && strcmp(netdevs[i].name, name) == 0)
            return &netdevs[i];
    return 0;
}

int netdev_count(void)
{
    int n = 0;
    for (int i = 0; i < NETDEV_MAX; i++)
        n += netdevs[i].used;
    return n;
}

/* an interface is up in the namespace at hand */
static int any_up(void)
{
    for (int i = 0; i < NETDEV_MAX; i++)
        if (netdevs[i].used && netdevs[i].up && netdevs[i].net == net_now())
            return 1;
    return 0;
}

struct netdev *net_route(uint32_t dst, uint32_t *hop)
{
    return fib_lookup(dst, hop);   /* (net/fib.c: tables and rules) */
}

struct netdev *net_addr_dev(uint32_t ip)
{
    if (!ip)
        return 0;
    for (int i = 0; i < NETDEV_MAX; i++)
        if (netdevs[i].ip && netdev_here(&netdevs[i]) && ip4_has(&netdevs[i], ip))
            return &netdevs[i];
    return 0;
}

int net_is_ours(uint32_t ip)
{
    return ((ip >> 24) == 127 && *lo_addr_of(net_now())) || net_addr_dev(ip) || ip4_lo_has(ip);
}

uint32_t net_src_for(uint32_t dst)
{
    if ((dst >> 24) == 127)
        return IP4(127, 0, 0, 1);
    struct netdev *own = net_addr_dev(dst);
    if (own)
        return ip4_primary(own, dst);
    if (ip4_lo_has(dst))
        return dst;
    uint32_t hop;
    struct netdev *d = net_route(dst, &hop);
    return !d ? 0 : net_route_src ? net_route_src : ip4_src(d, hop);
}

/* a packet to dst stays here: 127/8, or an up interface's address */
static int to_us(uint32_t dst)
{
    struct netdev *d = net_addr_dev(dst);
    return (dst >> 24) == 127 || (d && d->up) || (ip4_lo_has(dst) && *lo_up_of(net_now()));
}

/* dst is a broadcast this host takes: all ones, or an up interface's subnet's */
static struct netdev *bcast_dev(uint32_t dst)
{
    for (int i = 0; i < NETDEV_MAX; i++) {
        struct netdev *d = &netdevs[i];
        if (d->up && netdev_here(d) && (dst == 0xFFFFFFFF || ip4_bcast(d, dst)))
            return d;
    }
    return 0;
}

/* the limited broadcast, or a directed one of an interface up */
int net_is_broadcast(uint32_t dst)
{
    return dst == 0xFFFFFFFF || bcast_dev(dst) != 0;
}

/* ---- keyed hashes and rate limits ---- */

/* SipHash-2-4 of three words, under a key made at its first use: what
   RFC 6528's initial sequence numbers, SYN cookies and the IP ID take,
   so a peer cannot work them out from what it sees */
static uint64_t sip_k0, sip_k1;
static int sip_keyed;

static uint64_t rotl(uint64_t x, int b)
{
    return (x << b) | (x >> (64 - b));
}

#define SIPROUND do { \
    v0 += v1; v1 = rotl(v1, 13); v1 ^= v0; v0 = rotl(v0, 32); \
    v2 += v3; v3 = rotl(v3, 16); v3 ^= v2; \
    v0 += v3; v3 = rotl(v3, 21); v3 ^= v0; \
    v2 += v1; v1 = rotl(v1, 17); v1 ^= v2; v2 = rotl(v2, 32); \
} while (0)

uint64_t net_hash(uint64_t a, uint64_t b, uint64_t c)
{
    if (!sip_keyed) {
        sip_k0 = random_u64();
        sip_k1 = random_u64();
        sip_keyed = 1;
    }
    uint64_t v0 = sip_k0 ^ 0x736f6d6570736575ULL, v1 = sip_k1 ^ 0x646f72616e646f6dULL;
    uint64_t v2 = sip_k0 ^ 0x6c7967656e657261ULL, v3 = sip_k1 ^ 0x7465646279746573ULL;
    uint64_t m[4] = { a, b, c, (uint64_t)24 << 56 };   /* the last word: the length */
    for (int i = 0; i < 4; i++) {
        v3 ^= m[i];
        SIPROUND;
        SIPROUND;
        v0 ^= m[i];
    }
    v2 ^= 0xFF;
    SIPROUND;
    SIPROUND;
    SIPROUND;
    SIPROUND;
    return v0 ^ v1 ^ v2 ^ v3;
}

int net_rate_ok(struct net_rate *r, uint32_t per_sec, uint32_t burst)
{
    uint64_t now = ticks;
    if (now != r->at) {
        uint64_t add = (now - r->at) * per_sec / HZ;
        if (add) {
            r->tokens = add >= burst || r->tokens + add >= burst ? burst : r->tokens + (uint32_t)add;
            r->at = now;
        }
    }
    if (!r->tokens)
        return 0;
    r->tokens--;
    return 1;
}

/* ---- checksums ---- */

/* RFC 1071: the one's-complement sum comes out the same in either byte
   order (swapped once at the end), and 32-bit words added into 64 bits
   keep their carries: 32 bytes a step, not 2 (without SIMD, as the kernel
   is built, 3x as fast; the same sum as the byte-pair loop it replaced
   for 2 million lengths, offsets and initial sums) */
uint16_t inet_checksum(const void *data, size_t len, uint32_t sum)
{
    const uint8_t *p = data;
    uint64_t acc = 0;
    while (len >= 32) {
        uint32_t w[8];
        memcpy(w, p, 32);
        acc += (uint64_t)w[0] + w[1] + w[2] + w[3] + w[4] + w[5] + w[6] + w[7];
        p += 32;
        len -= 32;
    }
    while (len >= 4) {
        uint32_t w;
        memcpy(&w, p, 4);
        acc += w;
        p += 4;
        len -= 4;
    }
    if (len >= 2) {
        uint16_t h;
        memcpy(&h, p, 2);
        acc += h;
        p += 2;
        len -= 2;
    }
    if (len) {                          /* (the last odd byte: a word's first, high byte) */
        uint8_t b[2] = { p[0], 0 };
        uint16_t h;
        memcpy(&h, b, 2);
        acc += h;
    }
    acc = (acc & 0xFFFFFFFF) + (acc >> 32);
    acc = (acc & 0xFFFFFFFF) + (acc >> 32);
    acc = (acc & 0xFFFF) + (acc >> 16);
    acc = (acc & 0xFFFF) + (acc >> 16);
    acc = (acc & 0xFFFF) + (acc >> 16);
    uint64_t s = (uint64_t)sum + ntohs((uint16_t)acc);    /* (memory's order to the words' own) */
    while (s >> 16)
        s = (s & 0xFFFF) + (s >> 16);
    return htons((uint16_t)~s);
}

uint32_t pseudo_sum(uint32_t src, uint32_t dst, uint8_t proto, uint16_t len)
{
    return (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + proto + len;
}

/* ---- Ethernet ---- */

/* every frame sent goes through here: ETH_P_ALL packet sockets see it */
int eth_output(struct netdev *d, const uint8_t *frame, size_t len)
{
    if (d && d->nocarrier) {
        d->tx_dropped++;                /* (no link: nowhere to go) */
        return -1;
    }
    int r = d && d->send ? d->send(d, frame, len) : -1;
    if (r >= 0 && !d->l3)
        packet_rx(d, frame, len, 1);
    return r;
}

static int eth_send(struct netdev *d, const uint8_t *dst_mac, uint16_t type, const void *payload, size_t len)
{
    if (len > ETH_MTU)
        return -1;
    if (d->l3)                          /* the packet alone; IPv4 or IPv6 */
        return type == ETH_P_IP || type == ETH_P_IPV6 ? eth_output(d, payload, len) : -1;
    uint8_t *frame = kmalloc(ETH_HLEN + (len < 60 ? 60 : len));
    if (!frame)
        return -1;
    memcpy(frame, dst_mac, 6);
    memcpy(frame + 6, d->mac, 6);
    frame[12] = (uint8_t)(type >> 8);
    frame[13] = (uint8_t)type;
    memcpy(frame + ETH_HLEN, payload, len);
    size_t total = ETH_HLEN + len;
    if (total < 60) {                   /* the minimum frame, padded */
        memset(frame + total, 0, 60 - total);
        total = 60;
    }
    int r = eth_output(d, frame, total);
    kfree(frame);
    return r;
}

/* ---- ARP ---- */

#define ARP_ENTRIES 16

static struct {
    int index;                          /* the interface it was learnt on */
    uint32_t ip;
    uint8_t mac[6];
    uint8_t perm;                       /* ip neigh's: neither replaced nor pushed out */
    uint64_t when;
} arp_cache[ARP_ENTRIES];

/* Packets waiting for an address, oldest first: PARK_EACH for one
   neighbour (a datagram of 64 KiB is 45 fragments; the oldest goes for a
   new one, as on Linux), PARK_ALL in all. */
#define PARK_EACH CONFIG_ARP_PENDING    /* the profile's (Makefile default 64) */
#define PARK_ALL  (8 * PARK_EACH)
static struct parked *parked;
static int nparked;

static int parked_for(const struct parked *p, int index, int v6, const uint8_t *hop)
{
    return p->index == index && p->v6 == v6 && !memcmp(p->hop, hop, v6 ? 16 : 4);
}

/* *at off the list */
static struct parked *park_take(struct parked **at)
{
    struct parked *p = *at;
    *at = p->next;
    nparked--;
    return p;
}

struct parked *net_unpark(int index, int v6, const uint8_t *hop)
{
    for (struct parked **a = &parked; *a; a = &(*a)->next)
        if (parked_for(*a, index, v6, hop))
            return park_take(a);
    return 0;
}

int net_park(int index, int v6, const uint8_t *hop, const uint8_t *pkt, size_t len)
{
    int same = 0, asked = 0;
    uint64_t last = 0;
    for (struct parked *p = parked; p; p = p->next)
        if (parked_for(p, index, v6, hop))
            same++, asked = 1, last = p->asked;
    int ask = !asked || ticks - last >= HZ;
    if (same >= PARK_EACH)
        kfree(net_unpark(index, v6, hop));
    else if (nparked >= PARK_ALL)
        kfree(park_take(&parked));
    struct parked *n = kmalloc(sizeof *n + len);
    if (!n)
        return ask;                     /* (dropped; the address will be there for the next) */
    n->next = 0;
    n->index = index;
    n->v6 = v6;
    memset(n->hop, 0, sizeof n->hop);
    memcpy(n->hop, hop, v6 ? 16 : 4);
    n->when = ticks;
    n->asked = ask ? ticks : last;
    n->len = len;
    memcpy(n->data, pkt, len);
    struct parked **a = &parked;
    while (*a)
        a = &(*a)->next;
    *a = n;
    nparked++;
    return ask;
}

struct arp_pkt {
    uint16_t htype, ptype;
    uint8_t hlen, plen;
    uint16_t op;
    uint8_t sha[6];
    uint8_t spa[4];
    uint8_t tha[6];
    uint8_t tpa[4];
} __attribute__((packed));

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static const uint8_t *arp_lookup(struct netdev *d, uint32_t ip)
{
    for (int i = 0; i < ARP_ENTRIES; i++)
        if (arp_cache[i].ip == ip && arp_cache[i].index == d->index && arp_cache[i].when)
            return arp_cache[i].mac;
    return 0;
}

/* the ARP cache's entry i, for netlink's neighbours and /proc/net/arp: -1 past the end, 0 unused */
int arp_entry(int i, int *index, uint32_t *ip, uint8_t *mac, int *state)
{
    if (i < 0 || i >= ARP_ENTRIES)
        return -1;
    if (!arp_cache[i].when)
        return 0;
    *index = arp_cache[i].index;
    *ip = arp_cache[i].ip;
    memcpy(mac, arp_cache[i].mac, 6);
    *state = arp_cache[i].perm ? 3 : 2;
    return 1;
}

/* create: a new entry may be made (else only one there is updated) */
static void arp_learn(struct netdev *d, uint32_t ip, const uint8_t *mac, int create)
{
    int slot = -1, found = 0;
    uint64_t oldest = ~0ULL;
    for (int i = 0; i < ARP_ENTRIES; i++) {
        if (arp_cache[i].ip == ip && arp_cache[i].index == d->index && arp_cache[i].when) {
            slot = i;
            found = 1;
            break;
        }
        if (!arp_cache[i].perm && arp_cache[i].when < oldest) {
            oldest = arp_cache[i].when;
            slot = i;
        }
    }
    if ((!found && !create) || slot < 0)
        return;
    if (!found)
        arp_cache[slot].perm = 0;
    if (arp_cache[slot].perm)
        return;                         /* (as it was set) */
    arp_cache[slot].index = d->index;
    arp_cache[slot].ip = ip;
    memcpy(arp_cache[slot].mac, mac, 6);
    arp_cache[slot].when = ticks + 1;
    /* send what was waiting for this address */
    uint8_t hop[4];
    put32(hop, ip);
    for (struct parked *p; (p = net_unpark(d->index, 0, hop)); kfree(p))
        eth_send(d, mac, ETH_P_IP, p->data, p->len);
}

static int arp_slot(const struct netdev *d, uint32_t ip)
{
    for (int i = 0; i < ARP_ENTRIES; i++)
        if (arp_cache[i].ip == ip && arp_cache[i].index == d->index && arp_cache[i].when)
            return i;
    return -1;
}

int arp_drop(struct netdev *d, uint32_t ip)
{
    int i = arp_slot(d, ip);
    if (i < 0)
        return -ENOENT;
    memset(&arp_cache[i], 0, sizeof arp_cache[i]);
    return 0;
}

int arp_set(struct netdev *d, uint32_t ip, const uint8_t *mac, int perm)
{
    int i = arp_slot(d, ip);
    if (i >= 0)
        arp_cache[i].perm = 0;
    arp_learn(d, ip, mac, 1);
    i = arp_slot(d, ip);
    if (i < 0)
        return -ENOSPC;
    arp_cache[i].perm = (uint8_t)perm;
    return 0;
}

static void arp_flush(int index)
{
    for (int i = 0; i < ARP_ENTRIES; i++)
        if (arp_cache[i].index == index)
            memset(&arp_cache[i], 0, sizeof arp_cache[i]);
}

static void arp_send(struct netdev *d, uint16_t op, uint32_t spa, const uint8_t *tha, uint32_t tpa, const uint8_t *dst_mac)
{
    struct arp_pkt a;
    a.htype = htons(1);
    a.ptype = htons(ETH_P_IP);
    a.hlen = 6;
    a.plen = 4;
    a.op = htons(op);
    memcpy(a.sha, d->mac, 6);
    put32(a.spa, spa);
    memcpy(a.tha, tha, 6);
    put32(a.tpa, tpa);
    eth_send(d, dst_mac, ETH_P_ARP, &a, sizeof a);
}

/* arp_notify: here it is, for those who knew its address elsewhere */
void net_arp_notify(struct netdev *d)
{
    static const uint8_t all[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    if (d->conf[NC_ARP_NOTIFY] && d->up && !d->l3)
        for (const struct ip4a *a = d->a4; a; a = a->next)
            arp_send(d, 1, a->ip, all, a->ip, all);
}

/* a packet waits for ip's MAC on d: we asked */
static int arp_asked(const struct netdev *d, uint32_t ip)
{
    uint8_t hop[4];
    put32(hop, ip);
    for (const struct parked *p = parked; p; p = p->next)
        if (parked_for(p, d->index, 0, hop))
            return 1;
    return 0;
}

static void arp_rx(struct netdev *d, const uint8_t *p, size_t len)
{
    if (len < sizeof(struct arp_pkt))
        return;
    const struct arp_pkt *a = (const struct arp_pkt *)p;
    if (ntohs(a->htype) != 1 || ntohs(a->ptype) != ETH_P_IP)
        return;
    uint32_t spa = get32(a->spa), tpa = get32(a->tpa);
    /* learnt only from a neighbour on a subnet of the interface's (or one
       we asked for: a gateway by a route of its own), with a
       unicast address that is not ours; a new entry only from a packet
       to us (a request for our address, or the reply to ours), as Linux:
       anything else updates what is there, and no one fills the cache
       with gratuitous ARPs or poisons it from off the subnet (the
       audit's low list, ticket 0031) */
    int us = tpa && ip4_has(d, tpa);
    int neighbour = spa && (ip4_subnet(d, spa) || arp_asked(d, spa)) && !ip4_has(d, spa) && !ip4_bcast(d, spa) &&
                    !(a->sha[0] & 1);
    if (neighbour)
        arp_learn(d, spa, a->sha, us);
    if (ntohs(a->op) == 1 && us)        /* a request for us */
        arp_send(d, 2, tpa, a->sha, spa, a->sha);
}

/* ---- IPv4 ---- */

struct ip_hdr {
    uint8_t vhl, tos;
    uint16_t len, id, frag;
    uint8_t ttl, proto;
    uint16_t sum;
    uint8_t src[4], dst[4];
} __attribute__((packed));

/* The IP ID: a counter for each of 64 buckets the (source, destination,
   protocol) is hashed into, each started where the hash says, as Linux's
   ip_idents. One global counter showed every host how many packets this
   one sends to anyone (an idle scan; the audit's low list). */
#define IP_IDENTS 64
static uint16_t ip_idents[IP_IDENTS];

static uint16_t ip_ident(uint32_t src, uint32_t dst, uint8_t proto)
{
    uint64_t h = net_hash((uint64_t)src << 32 | dst, proto, 0x1d);
    return (uint16_t)((h >> 32) + ip_idents[h % IP_IDENTS]++);
}

/* to ourselves: queued, and handled by the outermost sender (no recursion
   through the stack, which a reply to a reply would otherwise be) */
#define LOOP_OWN   CONFIG_NET_LOOP       /* frames with room kept for them: the profile's (Makefile default 32) */
#define LOOP_SLOTS (LOOP_OWN >= 32 ? 1024 : LOOP_OWN)   /* more, each in a buffer of its own, as Linux's backlog of 1000
                                           (a datagram of 64 KiB is 45 frames for a veth's other end) */
#define LOOP_BIG   (4u << 20)           /* bytes of those at most */
static struct {
    size_t len, size;                   /* (size: big's; len is 0 once its device went) */
    struct ns *net;                     /* the namespace it was sent in (held) */
    uint8_t *big;                       /* its own buffer (one of more than a frame: lo takes 64 KiB, as Linux's; or many waiting) */
    struct netdev *dev;                 /* a frame for this one (net_dev_queue), or 0: a packet of ours, on lo */
} loopq[LOOP_SLOTS];
static uint8_t loop_own[LOOP_OWN][ETH_HLEN + VLAN_HLEN + ETH_MTU];     /* slot s's: s % LOOP_OWN (free while fewer wait than there are) */
static size_t loop_big;                 /* bytes in big buffers */
static unsigned loop_head, loop_tail;
static int loop_busy;

/* What is queued and what answers that, LOOP_BUDGET packets at most; the
   rest waits for the next call or the next tick (net_timer). Without an
   end it never ended when each packet made another (two ends answering
   each other, as a connection to itself does), with the big lock held:
   the machine stopped (ticket 0022, the audit's C6). (Once it stopped at
   what was queued at its start: each handshake over lo or a veth pair then
   waited for the tick, 10 ms.) */
#define LOOP_BUDGET 128
static int loop_defer;

static void loop_run(void)
{
    if (loop_busy || loop_defer)
        return;
    loop_busy = 1;
    for (int left = LOOP_BUDGET; left && loop_head != loop_tail; left--) {
        static uint8_t copy[ETH_HLEN + VLAN_HLEN + ETH_MTU];
        unsigned s = loop_head++ % LOOP_SLOTS;
        size_t n = loopq[s].len;
        struct ns *net = loopq[s].net, *was = net_ctx;
        uint8_t *big = loopq[s].big, *p = big ? big : copy;
        size_t size = loopq[s].size;
        loopq[s].big = 0;
        if (!big)
            memcpy(copy, loop_own[s % LOOP_OWN], n);
        net_ctx = net;                  /* (received in the namespace it was sent in, or its device's) */
        if (loopq[s].dev)
            net_rx(loopq[s].dev, p, n);
        else if (!n)
            ;                           /* (its device went meanwhile) */
        else if ((p[0] >> 4) == 6)
            ip6_rx_local(0, p, n, 1);
        else
            net_rx_ip_local(p, n, 1);   /* (in on lo) */
        if (big) {
            loop_big -= size;
            kfree(big);
        }
        net_ctx = was;
        net_put(net);
    }
    loop_busy = 0;
}

/* while TCP works on a connection nobody holds (closing, its timer, a
   segment for it), what it sends to ourselves waits: handled at once, an
   answer already queued (a RST) could free the connection under it */
void net_loop_defer(int on)
{
    if (on) {
        loop_defer++;
        return;
    }
    if (--loop_defer == 0)
        loop_run();
}

/* a packet in a buffer of its own (kmalloc's, the packet at its start)
   that its sender has no use for once it is sent: one to ourselves that is
   too big for a slot keeps the buffer, and this is 0 then; else it is
   still the sender's to free */
uint8_t *net_tx_own;

static int loop_put(struct ns *net, struct netdev *dev, const uint8_t *pkt, size_t len)
{
    if (loop_tail - loop_head >= LOOP_SLOTS)
        return -1;
    uint8_t *big = 0;
    if (len > sizeof loop_own[0] || loop_tail - loop_head >= LOOP_OWN) {
        if (loop_big + len > LOOP_BIG)
            return -1;
        if (pkt == net_tx_own && len > sizeof loop_own[0])
            big = net_tx_own, net_tx_own = 0;
        else if (!(big = kmalloc(len)))
            return -1;
        loop_big += len;
    }
    unsigned slot = loop_tail++ % LOOP_SLOTS;
    loopq[slot].big = big;
    if (big && big != pkt)
        memcpy(big, pkt, len);
    else if (!big)
        memcpy(loop_own[slot % LOOP_OWN], pkt, len);
    loopq[slot].len = loopq[slot].size = len;
    loopq[slot].net = net;
    loopq[slot].dev = dev;
    net_hold(net);
    loop_run();
    return 0;
}

static int loop_send(const uint8_t *pkt, size_t len)
{
    packet_lo(pkt, len, (pkt[0] >> 4) == 6 ? 0x86DD : ETH_P_IP);
    net_nif()->lo_packets++;
    net_nif()->lo_bytes += len;
    return loop_put(net_now(), 0, pkt, len);
}

/* handled as our own packets on lo are, by the outermost sender: a frame
   answered at once, inside its sender, would nest through the stack once
   for each answer (a veth pair's two ends talking to each other) */
int net_dev_queue(struct netdev *d, const uint8_t *frame, size_t len)
{
    return loop_put(d->net, d, frame, len);
}

static int ip_route(uint8_t *pkt, size_t total, uint32_t src, uint32_t dst, int local);
static int dev_out4(struct netdev *d, uint32_t hop, int bcast, uint8_t *pkt, size_t total);
static int xmit4(struct netdev *d, uint32_t hop, int bcast, const uint8_t *pkt, size_t total);

int net_eth_send(struct netdev *d, const uint8_t *mac, uint16_t type, const void *payload, size_t len)
{
    return eth_send(d, mac, type, payload, len);
}

int net_loop_send(const uint8_t *pkt, size_t len)
{
    return len <= 40 + 65535 ? loop_send(pkt, len) : -1;
}

int loopback_ok(void)
{
    struct ns *n = net_now();
    return *lo_up_of(n) && *lo_addr_of(n);
}

void lo_set_up(int up)
{
    struct ns *n = net_now();
    *lo_up_of(n) = up != 0;
    if (up && !*lo_addr_of(n))
        *lo_addr_of(n) = 1;             /* Linux's inetdev gives lo 127.0.0.1/8 */
}

struct net_tx_opt net_tx_opt;

int ip_dontfrag;                        /* the sender's IP_MTU_DISCOVER DO/PROBE: too big is EMSGSIZE */

static int ip_send_now(uint32_t src, uint32_t dst, uint8_t proto, const void *payload, size_t len, uint8_t *pkt);

/* what it sends to ourselves handled once its copy's frame is gone (a
   reply sent from inside nests that much less deep: send_seg's note) */
int ip_send(uint32_t src, uint32_t dst, uint8_t proto, const void *payload, size_t len)
{
    static uint8_t large[NET_DGRAM];    /* (past a frame: fragmented on the way out, ip_route) */
    size_t total = len + sizeof(struct ip_hdr);
    uint8_t *pkt = total <= ETH_MTU ? kmalloc(total) : large;
    net_loop_defer(1);
    int r = !pkt ? -ENOMEM : total > sizeof large ? -EMSGSIZE : ip_send_now(src, dst, proto, payload, len, pkt);
    net_tx_mark = 0, net_mc_noloop = 0, net_tx_opt = (struct net_tx_opt){ 0 }, net_fl = (struct net_flow){ 0 };     /* (answers made below are not the sender's) */
    if (pkt != large)
        kfree(pkt);
    net_loop_defer(0);
    return r;
}

/* ip_send of a payload already behind room for the header (the 20 bytes
   before seg are the caller's scratch): one copy less */
int ip_send_in(uint32_t src, uint32_t dst, uint8_t proto, uint8_t *seg, size_t len)
{
    net_loop_defer(1);
    int r = len + sizeof(struct ip_hdr) > NET_DGRAM ? -EMSGSIZE
          : ip_send_now(src, dst, proto, seg, len, seg - sizeof(struct ip_hdr));
    net_tx_mark = 0, net_mc_noloop = 0, net_tx_opt = (struct net_tx_opt){ 0 }, net_fl = (struct net_flow){ 0 };
    net_loop_defer(0);
    return r;
}

static __attribute__((noinline)) int ip_send_now(uint32_t src, uint32_t dst, uint8_t proto, const void *payload,
                                                 size_t len, uint8_t *pkt)
{
    int local = to_us(dst);
    uint8_t s4[4];
    put32(s4, src);
    net_flow_of(s4, 0, proto, net_tx_opt.tos, payload, len);
    if ((!local && net_tx_opt.oif != 1 && !any_up()) || len + sizeof(struct ip_hdr) > 65535)
        return len + sizeof(struct ip_hdr) > 65535 ? -EMSGSIZE : -1;
    uint32_t hop;
    struct netdev *od = local ? 0 : net_route(dst, &hop);
    if (od && len + sizeof(struct ip_hdr) > (size_t)route_mtu(od) && (proto == IPPROTO_TCP || ip_dontfrag))
        return -EMSGSIZE;               /* (more than its device's MTU, and DF meant: as Linux, EMSGSIZE) */
    if ((dst >> 24) == 127 && !loopback_ok())
        return -1;
    if (!src)
        src = net_src_for(dst);
    struct ip_hdr *h = (struct ip_hdr *)pkt;
    h->vhl = 0x45;
    h->tos = net_tx_opt.tos;
    h->len = htons((uint16_t)(sizeof *h + len));
    h->id = htons(ip_ident(src, dst, proto));
    h->frag = htons(0x4000);            /* don't fragment */
    h->ttl = net_tx_opt.ttl ? net_tx_opt.ttl : od && net_route_hops ? (uint8_t)net_route_hops : 64;
    net_tx_opt.ttl = net_tx_opt.tos = 0;
    h->proto = proto;
    h->sum = 0;
    put32(h->src, src);
    put32(h->dst, dst);
    h->sum = inet_checksum(h, sizeof *h, 0);
    if (payload != pkt + sizeof *h)     /* (ip_send_in's: in place already) */
        memcpy(pkt + sizeof *h, payload, len);
    return ip_route(pkt, sizeof *h + len, src, dst, local);
}

static int send_packet(uint8_t *pkt, size_t len, uint32_t dst);

int ip_send_packet(uint8_t *pkt, size_t len, uint32_t dst)
{
    int r = send_packet(pkt, len, dst);
    net_fl = (struct net_flow){ 0 };
    return r;
}

static int send_packet(uint8_t *pkt, size_t len, uint32_t dst)
{
    struct ip_hdr *h = (struct ip_hdr *)pkt;
    size_t hl = (size_t)(h->vhl & 15) * 4;
    if (len < sizeof *h || len > ETH_MTU || (h->vhl >> 4) != 4 || hl < 20 || hl > len)
        return -1;
    if (get32(h->dst))
        dst = get32(h->dst);
    else
        put32(h->dst, dst);
    net_fl.nosrc = 0;
    net_flow_of(h->src, 0, h->proto, h->tos, pkt + hl, len - hl);
    int local = to_us(dst);
    if ((!local && !any_up()) || ((dst >> 24) == 127 && !loopback_ok()))
        return -1;
    if (!get32(h->src))
        put32(h->src, net_src_for(dst));
    if (!h->id)
        h->id = htons(ip_ident(get32(h->src), dst, h->proto));
    h->len = htons((uint16_t)len);
    h->sum = 0;
    h->sum = inet_checksum(h, hl, 0);
    return ip_route(pkt, len, get32(h->src), dst, local);
}

/* out of d, fragmented if more than its MTU (RFC 791: each but the last a
   multiple of 8 bytes, DF clear, the options copied); TCP never is */
static int dev_out4(struct netdev *d, uint32_t hop, int bcast, uint8_t *pkt, size_t total)
{
    size_t mtu = (size_t)route_mtu(d), hl = (size_t)(pkt[0] & 15) * 4;
    if (total <= mtu)
        return xmit4(d, hop, bcast, pkt, total);
    if (pkt[9] == IPPROTO_TCP || ip_dontfrag || hl + 8 > mtu)
        return -EMSGSIZE;
    static uint8_t f[ETH_MTU];
    size_t chunk = (mtu - hl) & ~(size_t)7, data = total - hl;
    for (size_t off = 0; off < data; off += chunk) {
        size_t n = data - off < chunk ? data - off : chunk;
        struct ip_hdr *h = (struct ip_hdr *)f;
        memcpy(f, pkt, hl);
        h->len = htons((uint16_t)(hl + n));
        h->frag = htons((uint16_t)((off / 8) | (off + n < data ? 0x2000 : 0)));
        h->sum = 0;
        h->sum = inet_checksum(h, hl, 0);
        memcpy(f + hl, pkt + hl + off, n);
        int r = xmit4(d, hop, bcast, f, hl + n);
        if (r < 0)
            return r;
    }
    return 0;
}

/* where a packet to dst goes: 0 nowhere, 1 loopback, 2 broadcast out of
   *d, 3 out of *d to the next hop *hop */
static int route4(uint32_t src, uint32_t dst, int local, struct netdev **d, uint32_t *hop)
{
    *hop = 0;
    net_route_mtu = 0;
    if (dst == 0xFFFFFFFF) {            /* out of the socket's interface, or the source address's, else the first up */
        *d = net_tx_opt.oif ? netdev_by_index(net_tx_opt.oif) : net_addr_dev(src);
        if (!*d || !(*d)->up)
            *d = bcast_dev(dst);
        return *d ? 2 : 0;
    }
    if ((dst >> 28) == 14) {            /* a group: by the socket's interface, or as routed; not by a gateway */
        *d = net_route(dst, hop);
        *hop = dst;
        return net_tx_opt.oif == 1 ? 1 : *d ? 4 : 0;
    }
    if ((*d = bcast_dev(dst)))
        return 2;
    if (local)
        return 1;
    *d = net_route(dst, hop);
    return *d ? 3 : 0;
}

struct cgroup *net_tx_cg;
struct rx_pkt net_rx_pkt;

int cg_out(const uint8_t *pkt, size_t len, int ifindex)
{
    struct cgroup *cg = net_tx_cg;
    net_tx_cg = 0;                      /* (what it makes us send, a neighbour asked for: not the socket's) */
    return !cgskb_on || cgskb_allowed(cg, 1, pkt, len, ifindex);
}

int cg_in(struct cgroup *cg)
{
    return !cgskb_on || cgskb_allowed(cg, 0, net_rx_pkt.p, net_rx_pkt.len, net_rx_pkt.iif);
}

/* a whole packet of ours out: the filter's output and postrouting hooks
   (IP_FILTERED: dropped), routed again if output's NAT changed its
   destination (a dnat or redirect, as Linux's ip_route_me_harder) */
static int ip_route(uint8_t *pkt, size_t total, uint32_t src, uint32_t dst, int local)
{
    struct netdev *d = 0;
    uint32_t hop;
    int k = route4(src, dst, local, &d, &hop);
    if (!k)
        return -1;
    if (!nft_hook(NFT_OUTPUT, pkt, total, 0, k == 1 ? 1 : d->index))
        return IP_FILTERED;
    uint32_t nd = get32(pkt + 16);
    if (nd != dst && !(k = route4(src, nd, to_us(nd), &d, &hop)))
        return -1;
    if (!nft_hook(NFT_POSTROUTING, pkt, total, 0, k == 1 ? 1 : d->index) || !cg_out(pkt, total, k == 1 ? 1 : d->index))
        return IP_FILTERED;
    if (k == 1)
        return loop_send(pkt, total);
    if (k == 4 && pkt[9] != 2 && !net_mc_noloop && mc4_joined(nd, d->index))
        loop_send(pkt, total);          /* (joined here too: a copy, IP_MULTICAST_LOOP's default) */
    return dev_out4(d, hop, k == 2 || k == 4, pkt, total);
}

/* one frame's worth out of d: to everyone (bcast), or the next hop's MAC
   (asked for by ARP, the packet parked meanwhile) */
static int xmit4(struct netdev *d, uint32_t hop, int bcast, const uint8_t *pkt, size_t total)
{
    if (bcast && (hop >> 28) == 14) {   /* (RFC 1112: the group's low 23 bits) */
        uint8_t mac[6] = { 1, 0, 0x5E, (uint8_t)(hop >> 16 & 0x7F), (uint8_t)(hop >> 8), (uint8_t)hop };
        return eth_send(d, mac, ETH_P_IP, pkt, total);
    }
    if (bcast)
        return eth_send(d, broadcast, ETH_P_IP, pkt, total);
    if (d->l3)
        return eth_send(d, broadcast, ETH_P_IP, pkt, total);
    const uint8_t *mac = d->noarp ? d->mac : arp_lookup(d, hop);
    if (mac)
        return eth_send(d, mac, ETH_P_IP, pkt, total);
    /* park it and ask */
    uint8_t h4[4];
    put32(h4, hop);
    if (!net_park(d->index, 0, h4, pkt, total))
        return 0;                       /* (asked just now) */
    static const uint8_t zero[6];
    uint32_t from = get32(((const struct ip_hdr *)pkt)->src);
    arp_send(d, 1, ip4_has(d, from) ? from : ip4_src(d, hop), zero, hop, broadcast);
    return 0;
}

/* ---- ICMP ---- */

/* replies to other hosts: 1000 a second at most, 50 at once (Linux's
   icmp_msgs_per_sec and _burst); to ourselves, any number */
static struct net_rate icmp_rate;

static void icmp_rx(uint32_t src, uint32_t dst, const uint8_t *msg, size_t len)
{
    if (len < 8 || inet_checksum(msg, len, 0) != 0)
        return;
    if (msg[0] == 8) {                  /* echo request: answer it */
        /* not one to a broadcast or multicast address: one packet would
           bring an answer from every host (a smurf amplifier; the audit's
           low list) */
        if (dst == 0xFFFFFFFF || (dst >> 28) == 14 || bcast_dev(dst))
            return;
        if (!net_is_ours(src) && !net_rate_ok(&icmp_rate, 1000, 50))
            return;
        uint8_t *reply = kmalloc(len);
        if (!reply)
            return;
        memcpy(reply, msg, len);
        reply[0] = 0;
        reply[2] = reply[3] = 0;
        uint16_t sum = inet_checksum(reply, len, 0);
        memcpy(reply + 2, &sum, 2);
        ip_send(dst, src, IPPROTO_ICMP, reply, len);        /* (from the address asked, as Linux; a big one in fragments) */
        kfree(reply);
    } else if (msg[0] == 0) {
        icmp_rx_reply(src, msg, len);
    } else if (msg[0] == 3 || msg[0] == 11 || msg[0] == 12) {
        icmp_err_rx(src, msg, len);     /* (unreachable, time exceeded, parameter problem: 0093) */
    }
}

/* an ICMP error about a packet that came to us (pkt: its IP header on), as Linux's icmp_send: as much of it
   quoted as keeps the answer within 576 bytes (Linux's; RFC 792 asks for the header and 8 bytes); never about a broadcast, a multicast, a fragment or another ICMP error;
   rate limited as the echo replies */
static void icmp_error_from(const uint8_t *pkt, size_t total, uint8_t type, uint8_t code, uint32_t info, int router);

static void icmp_error(const uint8_t *pkt, size_t total, uint8_t type, uint8_t code)
{
    icmp_error_from(pkt, total, type, code, 0, 0);
}

/* info: the header's second word (a fragmentation-needed's next-hop MTU);
   router: about a packet being forwarded, so from our own address, not
   the one it was sent to */
static void icmp_error_from(const uint8_t *pkt, size_t total, uint8_t type, uint8_t code, uint32_t info, int router)
{
    const struct ip_hdr *h = (const struct ip_hdr *)pkt;
    size_t hl = (size_t)(h->vhl & 15) * 4;
    uint32_t src = get32(h->src), dst = get32(h->dst);
    if (dst == 0xFFFFFFFF || (dst >> 28) == 14 || bcast_dev(dst) || !src || (src >> 28) == 14 || bcast_dev(src))
        return;
    if (h->proto == IPPROTO_ICMP && total > hl && pkt[hl] != 0 && pkt[hl] != 8)
        return;                         /* (not about an error: no storms) */
    if (!net_is_ours(src) && !net_rate_ok(&icmp_rate, 1000, 50))
        return;
    size_t q = total < 576 - 20 - 8 ? total : 576 - 20 - 8;
    uint8_t msg[576];
    memset(msg, 0, 8);
    msg[0] = type, msg[1] = code;
    put32(msg + 4, info);
    memcpy(msg + 8, pkt, q);
    uint16_t sum = inet_checksum(msg, 8 + q, 0);
    memcpy(msg + 2, &sum, 2);
    ip_send(router ? 0 : dst, src, IPPROTO_ICMP, msg, 8 + q);
}

static void ip_rx_whole(const uint8_t *p, size_t total, int iif);

void net_rx_ip_local(const uint8_t *p, size_t len, int iif)
{
    if (len < sizeof(struct ip_hdr))
        return;
    const struct ip_hdr *h = (const struct ip_hdr *)p;
    size_t hl = (size_t)(h->vhl & 15) * 4;
    size_t total = ntohs(h->len);
    if ((h->vhl >> 4) != 4 || hl < 20 || total > len || total < hl)
        return;
    if (inet_checksum(h, hl, 0) != 0)
        return;
    uint16_t fr = ntohs(h->frag);
    if (!(fr & 0x3FFF)) {
        ip_rx_whole(p, total, iif);
        return;
    }
    /* a fragment to us (not a router: others' are not reassembled), before the filter sees it */
    uint32_t s4 = get32(h->src), d4 = get32(h->dst);
    if (!to_us(d4) && !bcast_dev(d4)) {
        /* another's: forwarded as it is, unless NAT is at work (it needs
           the ports: put together first, as Linux's conntrack does) */
        if (net_nif()->ip_forwarding && iif != 1 && !nft_nat_on())
            ip_rx_whole(p, total, iif);
        if (!net_nif()->ip_forwarding || iif == 1 || !nft_nat_on())
            return;
    }
    uint8_t s16[16] = { [10] = 0xFF, [11] = 0xFF }, d16[16] = { [10] = 0xFF, [11] = 0xFF };
    put32(s16 + 12, s4);
    put32(d16 + 12, d4);
    uint8_t *w;
    long r = frag_in(0, s16, d16, ntohs(h->id), h->proto, p, hl, (size_t)(fr & 0x1FFF) * 8, (fr & 0x2000) != 0, p + hl,
                     total - hl, &w);
    if (r <= 0)
        return;
    struct ip_hdr *wh = (struct ip_hdr *)w;
    wh->len = htons((uint16_t)r);
    wh->frag = 0;
    wh->sum = 0;
    wh->sum = inet_checksum(wh, hl, 0);
    ip_rx_whole(w, (size_t)r, iif);
    kfree(w);
}

/* a packet to another host, in on iif: routed on (RFC 1812's essentials):
   its TTL down by one (time exceeded at the end), no route: network
   unreachable, too big with DF: fragmentation needed with the next hop's
   MTU, else fragmented on the way out; the filter's forward and
   postrouting hooks between (NAT's source part at postrouting) */
static void ip_forward(uint8_t *p, size_t total, int iif)
{
    struct ip_hdr *h = (struct ip_hdr *)p;
    uint32_t dst = get32(h->dst);
    if (iif == 1 || dst == 0 || (dst >> 28) >= 14 || (get32(h->src) >> 28) >= 14)
        return;                         /* (from lo, to a multicast or reserved group: not routed) */
    if (h->ttl <= 1) {
        icmp_error_from(p, total, 11, 0, 0, 1);
        return;
    }
    uint32_t hop;
    uint32_t mark_was = net_tx_mark;
    net_tx_mark = nft_mark();           /* (prerouting's: ip rule fwmark) */
    struct net_flow fl_was = net_fl;
    size_t hl = (size_t)(h->vhl & 15) * 4;
    net_fl = (struct net_flow){ .iif = iif };
    net_flow_of(h->src, 0, h->proto, h->tos, p + hl, ntohs(h->frag) & 0x1FFF ? 0 : total - hl);
    struct netdev *d = net_route(dst, &hop);
    net_tx_mark = mark_was;
    net_fl = fl_was;
    if (!d || !d->up || d->master) {
        int e = d ? -ENETUNREACH : net_noroute();
        if (e != -EINVAL)               /* (a blackhole says nothing) */
            icmp_error_from(p, total, 3, e == -EACCES ? 13 : e == -EHOSTUNREACH, 0, 1);
        return;
    }
    size_t mtu = (size_t)route_mtu(d);
    if (total > mtu && (ntohs(h->frag) & 0x4000)) {
        icmp_error_from(p, total, 3, 4, (uint32_t)mtu, 1);
        return;
    }
    h->ttl--;
    h->sum = 0;
    h->sum = inet_checksum(h, (size_t)(h->vhl & 15) * 4, 0);
    if (!nft_hook(NFT_FORWARD, p, total, iif, d->index) || !nft_hook(NFT_POSTROUTING, p, total, iif, d->index))
        return;
    int was = ip_dontfrag;
    ip_dontfrag = 0;                    /* (the sender's choice is its DF bit, looked at above) */
    dev_out4(d, hop, 0, p, total);
    ip_dontfrag = was;
}

/* a whole packet, its header checked. The filter's and NAT's hooks may
   change it (NAT: addresses and ports), so it is worked on in a copy of
   ours when NAT or forwarding is on */
static void ip_rx_whole(const uint8_t *in, size_t total, int iif)
{
    uint8_t *p = (uint8_t *)in, *big = 0;
    if (net_nif()->ip_forwarding || nft_nat_on()) {    /* (the copy from the heap: this is deep in lo's nesting) */
        if (!(big = kmalloc(total)))
            return;
        p = big;
        memcpy(p, in, total);
    }
    const struct ip_hdr *h = (const struct ip_hdr *)p;
    size_t hl = (size_t)(h->vhl & 15) * 4;
    if (!nft_hook(NFT_PREROUTING, p, total, iif, 0))
        goto out;
    uint32_t dst = get32(h->dst);       /* (after prerouting's NAT) */
    int mc = (dst >> 28) == 14;
    if (mc ? !mc4_joined(dst, iif) : !to_us(dst) && !bcast_dev(dst)) {
        if (net_nif()->ip_forwarding)
            ip_forward(p, total, iif);
        goto out;
    }
    if (!nft_hook(NFT_INPUT, p, total, iif, 0))
        goto out;
    uint32_t src = get32(h->src);       /* (after input's NAT) */
    net_rx_pkt = (struct rx_pkt){ p, total, iif };
    int raw = raw_ip_rx(p, total, h->proto, src, dst);
    const uint8_t *payload = p + hl;
    size_t plen = total - hl;
    switch (h->proto) {
    case IPPROTO_ICMP: icmp_rx(src, dst, payload, plen); break;
    case IPPROTO_UDP:
        if (!udp_rx(src, dst, payload, plen))
            icmp_error(p, total, 3, 3); /* (no socket: port unreachable, as Linux) */
        break;
    case IPPROTO_TCP:
        if (!mc)
            tcp_rx(src, dst, payload, plen);
        break;
    case 2: igmp_rx(dst, payload, plen, iif); break;
    default:
        if (!raw)
            icmp_error(p, total, 3, 2); /* (a protocol nobody takes: protocol unreachable, as Linux) */
        break;
    }
out:
    kfree(big);
}

/* A packet from an interface no host sends (ticket 0022, the audit's H3):
   from 127/8 or to it (127/8 is lo's alone), from one of our own
   addresses, from a multicast or broadcast address, or from 0.0.0.0 to
   anything but a broadcast (a host with no address yet: DHCP). */
static int martian(const uint8_t *p, size_t len, int iif)
{
    if (len < sizeof(struct ip_hdr))
        return 1;
    const struct ip_hdr *h = (const struct ip_hdr *)p;
    uint32_t src = get32(h->src), dst = get32(h->dst);
    const struct netdev *in = netdev_by_index(iif);
    if (((src >> 24) == 127 || (dst >> 24) == 127) && !(in && in->conf[NC_ROUTE_LOCALNET]))
        return 1;
    if ((src >> 28) == 14 || src == 0xFFFFFFFF || bcast_dev(src))
        return 1;
    if (src == 0)
        return dst != 0xFFFFFFFF && !bcast_dev(dst);
    return net_addr_dev(src) != 0 || ip4_lo_has(src);
}

/* an IP packet from an interface (not from ourselves: loop_run) */
/* net.ipv4.conf.{all,default,NAME}.rp_filter: the higher of all's and the
   device's, as Linux; a device's own is default's until it is set. 1 strict: the source must route back out of the interface it
   came in on; 2 loose: out of any. Dropped otherwise (spoofed sources;
   RFC 3704). DHCP is not hurt: udhcpc listens on a packet socket until
   its address is set, and a source of 0 is not looked at. */
static int rp_ok(const uint8_t *p, int iif)
{
    const int *rp = net_nif()->ip_rp_filter;    /* all, default */
    const struct netdev *in = netdev_by_index(iif);
    int own = in && in->conf[NC_RP_FILTER] != 0xFF ? in->conf[NC_RP_FILTER] : rp[1];
    int mode = rp[0] > own ? rp[0] : own;
    uint32_t src = get32(((const struct ip_hdr *)p)->src), hop;
    if (!mode || !src)
        return 1;
    /* (the way back: from its destination to its source) */
    struct net_flow fl_was = net_fl;
    net_fl = (struct net_flow){ 0 };
    memcpy(net_fl.src, ((const struct ip_hdr *)p)->dst, 4);
    struct netdev *d = net_route(src, &hop);
    net_fl = fl_was;
    return d && (mode == 2 || d->index == iif);
}

static void ip_rx_wire(const uint8_t *p, size_t len, int iif)
{
    if (!martian(p, len, iif) && rp_ok(p, iif))
        net_rx_ip_local(p, len, iif);
}

/* an interface's ARP entries and waiting packets, when it goes */
static void forget_dev(int index)
{
    arp_flush(index);
    for (struct parked **a = &parked; *a;)
        if ((*a)->index == index)
            kfree(park_take(a));
        else
            a = &(*a)->next;
    for (unsigned q = loop_head; q != loop_tail; q++)
        if (loopq[q % LOOP_SLOTS].dev && loopq[q % LOOP_SLOTS].dev->index == index) {
            loopq[q % LOOP_SLOTS].dev = 0;
            loopq[q % LOOP_SLOTS].len = 0;
        }
    ip6_dev_gone(index);
}

void net_rx_l3(struct netdev *d, const uint8_t *pkt, size_t len)
{
    d->rx_packets++;
    d->rx_bytes += len;
    struct ns *was = net_ctx, *net = d->net;
    net_hold(net);                      /* (its last socket may go with what this packet does) */
    net_ctx = net;
    if (len && (pkt[0] >> 4) == 6)
        ip6_rx_wire(d, pkt, len);
    else
        ip_rx_wire(pkt, len, d->index);
    net_ctx = was;
    net_put(net);
}

void net_rx(struct netdev *d, const uint8_t *frame, size_t len)
{
    if (len < ETH_HLEN)
        return;
    d->rx_packets++;
    d->rx_bytes += len;
    struct ns *was = net_ctx, *net = d->net;
    net_hold(net);
    net_ctx = net;
    packet_rx(d, frame, len, 0);
    net_rx_frame(d, frame, len);
    net_ctx = was;
    net_put(net);
}

void net_rx_frame(struct netdev *d, const uint8_t *frame, size_t len)
{
    uint16_t type = (uint16_t)(frame[12] << 8 | frame[13]);
    if ((type == 0x8100 || type == 0x88A8) && vlan_rx(d, frame, len))
        return;                         /* (before a bridge has it, as Linux) */
    if (d->master) {                    /* a bridge's port: the bridge's to forward, or take */
        br_rx(d, frame, len);
        return;
    }
    if (type == ETH_P_ARP)
        arp_rx(d, frame + ETH_HLEN, len - ETH_HLEN);
    else if (type == ETH_P_IP)
        ip_rx_wire(frame + ETH_HLEN, len - ETH_HLEN, d->index);
    else if (type == ETH_P_IPV6)
        ip6_rx_wire(d, frame + ETH_HLEN, len - ETH_HLEN);
}

/* a parked packet whose next hop never answered: its sender told host unreachable, as Linux's neighbour
   failure does (the offender: our own address; ticket 0093) */
static void arp_failed(struct netdev *d, const uint8_t *pkt, size_t total)
{
    const struct ip_hdr *h = (const struct ip_hdr *)pkt;
    size_t hl = (size_t)(h->vhl & 15) * 4;
    if (!d || total < hl + 8)
        return;
    size_t q = total < 576 - 20 - 8 ? total : 576 - 20 - 8;
    uint8_t msg[576];
    memset(msg, 0, 8);
    msg[0] = 3, msg[1] = 1;
    memcpy(msg + 8, pkt, q);
    struct ns *was = net_ctx;
    net_ctx = d->net;
    icmp_err_rx(get32(h->src), msg, 8 + q);
    net_ctx = was;
}

void net_timer(void)
{
    loop_run();                         /* (what answers to ourselves left for later) */
    ip4_timer();
    /* (with every interface down too: TCP's timeouts end connections then, and free closed ones) */
    /* parked packets older than three seconds: give up (IPv6's neighbours
       are asked and given up by ip6_timer: here, later, only what one that
       was pushed out of its table left). From the start again after each:
       telling its sender may park or free others. */
    for (struct parked **a = &parked; *a;) {
        if (ticks - (*a)->when <= (uint64_t)((*a)->v6 ? 6 : 3) * HZ) {
            a = &(*a)->next;
            continue;
        }
        struct parked *p = park_take(a);
        if (!p->v6)
            arp_failed(netdev_any(p->index), p->data, p->len);
        kfree(p);
        a = &parked;
    }
    tcp_timer();
    ip6_timer();
    br_timer();
}

/* ---- a namespace's making and end ---- */

/* The end is a thread's work: the last hold may go deep in the stack,
   with a packet of the namespace's in hand (as Linux's cleanup_net, a
   workqueue's). The devices first: a veth with its other end, a TUN let go
   by its file, a bridge; a card goes back to the first namespace. */
static struct ns *dying;
static int reaper;

static void ns_end(struct ns *n)
{
    for (int i = 0; i < NETDEV_MAX; i++) {
        struct netdev *d = &netdevs[i];
        if (!d->used || d->net != n)
            continue;
        if (d->veth) {
            veth_del(d);
        } else if (d->bridge) {
            br_del(d);
        } else if (d->dummy || d->vlan_proto) {
            vdev_del(d);
        } else if (d->gone) {
            d->gone(d);
            netdev_free(d);
        } else {
            netdev_move(d, net_first(), 0, 1);
        }
    }
    loop_run();                         /* (packets of its own still queued: they hold it) */
}

static void reap(void *arg)
{
    (void)arg;
    for (;;) {
        struct ns **p = &dying;
        while (*p) {
            struct ns *n = *p;
            if (n->net.dying == 1) {
                n->net.dying = 2;
                ns_end(n);
                continue;               /* (from the start of this one again) */
            }
            if (n->net.holds) {
                p = &n->net.next_dying;
                continue;
            }
            *p = n->net.next_dying;
            fib_ns_gone(n->net.nif, n);
            for (struct ip4a *a = n->net.nif->lo4, *nx; a; a = nx) {
                nx = a->next;
                kfree(a);
            }
            ip6_ns_gone(n);
            nh_ns_gone(n);
            frag_ns_gone(n);
            tcp_ns_gone(n);
            nft_ns_gone(n->net.nif, n);
            kfree(n->net.nif);
            kfree(n);
        }
        if (dying)
            sleep_nointr_until(&dying, ticks + HZ / 10);
        else
            sleep_nointr(&dying);
    }
}

void net_ns_dying(struct ns *n)
{
    if (n->net.dying)
        return;
    n->net.dying = 1;
    n->net.next_dying = dying;
    dying = n;
    wakeup(&dying);
}

int net_ns_new(struct ns *n)
{
    if (!reaper && !kthread_create(reap, 0, "netns", 0))
        return -ENOMEM;
    reaper = 1;
    n->net.nif = kzalloc(sizeof *n->net.nif);
    if (!n->net.nif)
        return -ENOMEM;
    static const struct netif fresh = NETIF_DEFAULTS;
    *n->net.nif = fresh;
    return 0;
}

/* ip=CLIENT:SERVER:GATEWAY:NETMASK:HOST:DEVICE:AUTOCONF on the command line,
   as Linux (its static form): an address before the first program. Without
   it no interface has one, nor is up. */
static const char *ip_param;

void net_ip_param(const char *v)
{
    ip_param = v;
}

/* a.b.c.d, the n bytes at s; 0: no such */
static int ip4_text(const char *s, size_t n, uint32_t *v)
{
    uint32_t a = 0;
    size_t k = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t b = 0;
        size_t from = k;
        while (k < n && k - from < 3 && s[k] >= '0' && s[k] <= '9')
            b = b * 10 + (uint32_t)(s[k++] - '0');
        if (k == from || b > 255 || (i < 3 && (k >= n || s[k++] != '.')))
            return 0;
        a = a << 8 | b;
    }
    *v = a;
    return k == n;
}

static const char *ip_configure(void)
{
    enum { CLIENT, SERVER, GATEWAY, NETMASK, HOST, DEVICE, AUTOCONF, FIELDS };
    const char *f[FIELDS];
    size_t l[FIELDS];
    const char *s = ip_param;
    if (!strcmp(s, "off") || !strcmp(s, "none"))
        return 0;
    for (int i = 0; i < FIELDS; i++) {
        f[i] = s;
        while (*s && *s != ':')
            s++;
        l[i] = (size_t)(s - f[i]);
        if (*s)
            s++;
    }
    if (*s || l[SERVER] || l[HOST])
        return "a server, a host name and DNS servers are not done";
    if (l[AUTOCONF] && !(l[AUTOCONF] == 3 && !memcmp(f[AUTOCONF], "off", 3)) && !(l[AUTOCONF] == 4 && !memcmp(f[AUTOCONF], "none", 4)))
        return "no DHCP here";
    struct ip4a a = { 0 };
    uint32_t gw = 0;
    if (!ip4_text(f[CLIENT], l[CLIENT], &a.ip))
        return "an address, ip=ADDRESS::GATEWAY:NETMASK::DEVICE:off (no DHCP here)";
    if (!a.ip || a.ip >> 24 == 127 || a.ip >> 28 >= 14)
        return "not an interface's address";
    a.mask = a.ip >> 31 == 0 ? 0xFF000000u : a.ip >> 30 == 2 ? 0xFFFF0000u : 0xFFFFFF00u;
    if (l[NETMASK] && (!ip4_text(f[NETMASK], l[NETMASK], &a.mask) || !a.mask || (~a.mask & (~a.mask + 1))))
        return "not a netmask";
    if (l[GATEWAY] && (!ip4_text(f[GATEWAY], l[GATEWAY], &gw) || ((gw ^ a.ip) & a.mask) || gw == a.ip))
        return "the gateway is not on its network";
    struct netdev *d = 0;
    for (int i = 0; i < NETDEV_MAX && !d; i++)
        if (netdevs[i].used && (!l[DEVICE] || (strlen(netdevs[i].name) == l[DEVICE] && !memcmp(netdevs[i].name, f[DEVICE], l[DEVICE]))))
            d = &netdevs[i];
    if (!d)
        return "no such interface (yet)";
    a.peer = a.ip;
    a.bcast = a.mask < 0xFFFFFFFEu ? a.ip | ~a.mask : 0;
    if (ip4_add(d->index, &a, 1, 0) < 0)
        return "no memory";
    d->up = 1;
    if (gw) {
        netif.gw = gw;
        netif.gw_index = d->index;
    }
    kprintf("rainyday: net %s %u.%u.%u.%u by ip=\n", d->name, a.ip >> 24, a.ip >> 16 & 255, a.ip >> 8 & 255, a.ip & 255);
    return 0;
}

void net_init(void)
{
    virtio_net_init();
    e1000_init();
    if (netdev_count())
        kprintf("rainyday: net %d interface%s\n", netdev_count(), netdev_count() == 1 ? "" : "s");
    const char *bad = ip_param ? ip_configure() : 0;
    if (bad)
        kprintf("rainyday: cannot use 'ip=%s': %s\n", ip_param, bad);
}

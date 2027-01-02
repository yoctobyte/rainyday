/* Rainyday: networking. Ethernet interfaces (eth0, eth1, ...: one per card a
   driver found), IPv4 with ARP, ICMP echo, UDP and TCP, and BSD sockets on
   top. Packets are handled in the receive interrupt; the kernel runs with
   interrupts off, so there is no locking. */
#ifndef RAINYDAY_NET_H
#define RAINYDAY_NET_H

#include <stdint.h>
#include "../endian.h"
#include "config.h"
#include <stddef.h>

#define ETH_MTU   1500
#define NET_DGRAM CONFIG_NET_DGRAM      /* the largest datagram built whole (the profile's; Makefile default 65536) */
#define ETH_HLEN  14
#define VLAN_HLEN 4                      /* an 802.1Q tag, beside the MTU */
#define ETH_P_IP  0x0800
#define ETH_P_ARP 0x0806
#define ETH_P_IPV6 0x86DD

#define IPPROTO_ICMP 1
#define IPPROTO_TCP  6
#define IPPROTO_UDP  17
#define IPPROTO_ICMPV6 58

/* byte order */
static inline uint16_t htons(uint16_t v) { return to_be16(v); }
static inline uint16_t ntohs(uint16_t v) { return to_be16(v); }
static inline uint32_t htonl(uint32_t v) { return to_be32(v); }
static inline uint32_t ntohl(uint32_t v) { return to_be32(v); }

#define IP4(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

/* an Ethernet interface; its ifindex is its place in netdevs + 2 (lo is 1) */
#ifdef CONFIG_MMU
#define NETDEV_MAX 32
#else
#define NETDEV_MAX 16
#endif
#define NETDEV_INDEX0 2

/* an interface's own settings, each done as set (fs/procfs.c takes no other values) */
enum {
    NC_RP_FILTER,               /* 0..2; 0xFF: never set, conf/default's */
    NC_ROUTE_LOCALNET,          /* 1: 127/8 is not a martian on it */
    NC_PROMOTE,                 /* 1: a secondary address takes its primary's place; 0xFF: never set, conf/default's */
    NC_ARP_NOTIFY,              /* 1: a gratuitous ARP when it comes up or its MAC changes */
    NC_ACCEPT_RA,               /* 0: router advertisements not listened to */
    NC_AUTOCONF,                /* 0: no addresses from their prefixes */
    NC_ACCEPT_DAD,              /* 0: a new address is usable at once */
    NC_DISABLE6,                /* 1: no IPv6 on it: no addresses, nothing received (ip6_disable) */
    NC_ADDR_GEN,                /* addr_gen_mode: 1: no link-local address of its own; conf/default's at first */
    NC_HOP_LIMIT,               /* IPv6's hop limit out of it, 1..255: conf/default's, a router's, or written */
    NC_N
};

/* an IPv4 address of an interface (net/addr4.c), host byte order */
struct ip4a {
    struct ip4a *next;
    uint32_t ip, peer, mask;            /* peer: the other end's, or ip again; the subnet is peer's */
    uint32_t bcast;                     /* the broadcast address given with it; 0: none was */
    uint32_t metric;                    /* its subnet's route's */
    uint64_t valid, pref;               /* its lifetimes' ends, in ticks; 0: forever */
    uint8_t scope, proto;               /* RT_SCOPE_*, IFAPROT_* */
    uint8_t secondary;                  /* its subnet has a primary before it */
    uint8_t noprefix, noroute;          /* no route to its subnet: so asked, or the route deleted since */
    char label[16];                     /* "eth0:1"; "": the interface's name */
};

struct netdev {
    int used;
    char name[16];
    int index;
    struct ns *net;              /* the network namespace it is in */
    uint8_t mac[6];
    uint32_t ip;                 /* the first of its addresses (host byte order); 0: none */
    struct ip4a *a4;             /* all of them (net/addr4.c) */
    int up;                      /* IFF_UP: what ip link set says, not the link */
    int nocarrier;               /* its driver says the link is down (Linux's carrier off) */
    int l3;                      /* no link layer: bare IPv4 packets (a TUN), no ARP */
    int mtu;                     /* ip link set mtu, SIOCSIFMTU (0: ETH_MTU) */
    uint64_t rx_packets, tx_packets, rx_bytes, tx_bytes, rx_dropped, tx_dropped;
    int (*send)(struct netdev *d, const void *frame, size_t len);    /* its driver */
    /* its address changed (ip link set X address, SIOCSIFHWADDR): the
       card told, before d->mac is; 0, or a negative errno. None: it
       cannot be changed */
    int (*set_mac)(struct netdev *d, const uint8_t *mac);
    void *priv;                  /* the driver's */
    /* its namespace ended, and it with it (a TUN: its file let go); none:
       the device goes back to the first namespace (a card) */
    void (*gone)(struct netdev *d);
    uint8_t conf[NC_N];          /* its /proc/sys/net/ipv{4,6}/conf/NAME (NC_*) */
    int veth;                    /* one end of a pair (net/veth.c); priv: the other */
    char slot[16];               /* its PCI function (0000:BB:DD.F: sysfs's device link), or "" */
    int bridge;                  /* a bridge (net/bridge.c) */
    int dummy, noarp;            /* net/vlan.c: a dummy; no addresses asked for (all go to one MAC) */
    int vlan_proto, vlan, lower; /* a VLAN: its tag's type (0: none) and number, and the interface below (its index) */
    int master;                  /* the bridge it is a port of (its index), or 0 */
    char qdisc[12];              /* its root qdisc set by tc (one that shapes nothing), or "": the default */
    uint32_t qhandle;
    int tfilters;                /* tc filters on it (u32 with csum actions alone) */
};

struct fib_rule;
struct nft_net;
/* what is a network namespace's, but no interface's own (the first's:
   netif; another's made with it, net_ns_new) */
struct netif {
    uint32_t gw;            /* the default route's gateway, by interface gw_index (host order) */
    int gw_index;
    /* lo, as on Linux: down and without an address until init brings it
       up; up, it gets 127.0.0.1/8 unless it has an address */
    int lo_up, lo_addr;
    uint64_t lo_packets, lo_bytes;      /* sent over lo, and so received */
    int ip_forwarding;           /* /proc/sys/net/ipv4/ip_forward: IPv4 routed between its interfaces */
    int ip_rp_filter[2];         /* net.ipv4.conf.{all,default}.rp_filter: 0 off, 1 strict, 2 loose */
    int ip_promote[2];           /* net.ipv4.conf.{all,default}.promote_secondaries */
    struct ip4a *lo4;            /* lo's addresses beside 127.0.0.1 (net/addr4.c) */
    int tcp_rfc1337;             /* net.ipv4.tcp_rfc1337: a RST in TIME_WAIT ignored (RFC 1337) */
    int tcp_early_retrans;       /* net.ipv4.tcp_early_retrans: 3, a probe before the timer (tcp.c's probe); 0, none */
    int tcp_dsack;               /* net.ipv4.tcp_dsack: with it, what came twice told of (RFC 2883) */
    int tcp_sack;                /* net.ipv4.tcp_sack: selective acknowledgement offered and taken (RFC 2018) */
    uint32_t ping_group_lo, ping_group_hi;   /* net.ipv4.ping_group_range */
    int port_lo, port_hi;        /* net.ipv4.ip_local_port_range: what a socket without a port gets (ephemeral_port) */
    int port_free;               /* net.ipv4.ip_unprivileged_port_start: below it CAP_NET_BIND_SERVICE */
    int keepalive[3];            /* net.ipv4.tcp_keepalive_{time,intvl,probes}: a socket's that sets none */
    int somaxconn;               /* net.core.somaxconn: the most listen's backlog may be */
    int addr_gen6;               /* net.ipv6.conf.default.addr_gen_mode: a new interface's */
    int hlim6[3];                /* net.ipv6.conf.{all,default,lo}.hop_limit: a socket's with no route, a new interface's, lo's */
    struct fib_rule *rules[2];   /* its rules, IPv4's and IPv6's, once changed; 0: Linux's defaults (net/fib.c) */
    struct nft_net *nft;         /* its packet filter, once it has one (net/nft.c) */
};

struct ns;
extern struct netif netif;
#define PING_GROUP_ALL 2147483647u       /* (ping sockets for everyone: socket.c) */
#define SOMAXCONN_MAX 128                /* (each connection not yet accepted has its buffers: more would be a peer's to fill) */
#define NETIF_DEFAULTS                                                                                   \
    { .hlim6 = { 64, 64, 64 }, .ping_group_hi = PING_GROUP_ALL, .port_lo = 49152, .port_hi = 65535, .port_free = 1024,           \
      .tcp_sack = 1, .tcp_dsack = 1, .tcp_early_retrans = 3, .keepalive = { 7200, 75, 9 }, .somaxconn = SOMAXCONN_MAX }
extern struct netdev netdevs[NETDEV_MAX];

/* a new interface, named prefix and the lowest number free (eth0, eth1),
   in namespace net (netdev_new: a card's driver's, the first); 0 when
   there is no room */
struct netdev *netdev_new_in(struct ns *net, const char *prefix);
struct netdev *netdev_new(const char *prefix);
/* the interface is there, and in the namespace at hand */
int netdev_here(const struct netdev *d);
void net_arp_notify(struct netdev *d);
/* into another namespace, down and without addresses, named name (or, that
   taken there and any set, devN); 0 or a negative errno */
int netdev_move(struct netdev *d, struct ns *to, const char *name, int any);
/* its flags changed: a veth's other end hears of it */
void netdev_set_up(struct netdev *d, int up);
/* veth pairs (net/veth.c): one end in each namespace, by name ("": vethN) */
int veth_add(struct ns *net, const char *name, struct ns *pnet, const char *pname, struct netdev **out);
int veth_del(struct netdev *d);
int vdev_add(const char *want, struct netdev *lower, int proto, int id, struct netdev **out);     /* a VLAN, or (lower 0) a dummy */
int vdev_del(struct netdev *d);
int vlan_rx(struct netdev *d, const uint8_t *frame, size_t len);
void vlan_link(struct netdev *d, int updown);
void vlan_mac(struct netdev *d, const uint8_t *was);
void vlan_lower_gone(struct netdev *d);
void net_rx_frame(struct netdev *d, const uint8_t *frame, size_t len);     /* net_rx, its counting done */
/* ip neigh: entry i's state for arp_entry and ip6_neigh_at's 1: asking 1, known 2, permanent 3 */
int arp_set(struct netdev *d, uint32_t ip, const uint8_t *mac, int perm);  /* -ENOSPC: all permanent */
int arp_drop(struct netdev *d, uint32_t ip);
int ip6_neigh_set(struct netdev *d, const uint8_t *a, const uint8_t *mac, int perm);
int ip6_neigh_drop(struct netdev *d, const uint8_t *a);
void ip6_neigh_flush(int index);
void veth_link(struct netdev *d);
/* tell rtnetlink's listeners in d's namespace what d is now, or that it goes (netlink.c) */
void nl_link_notice(struct netdev *d, int gone);
int netdev_operstate(const struct netdev *d);    /* IF_OPER_*: 6 up, 2 down, 3 up but what is below it down */
/* a frame for d, received at the next chance (the loop queue, net.c) */
/* packets waiting for a neighbour's MAC, IPv4 and IPv6 (net.c); hop: 16 bytes, an IPv4 one in its first four */
struct parked {
    struct parked *next;
    int index;                          /* the interface it goes out of */
    int v6;
    uint8_t hop[16];
    uint64_t when, asked;               /* asked: when the neighbour was last asked for */
    size_t len;
    uint8_t data[];
};
int net_park(int index, int v6, const uint8_t *hop, const uint8_t *pkt, size_t len);     /* 1: ask for it now (not within the last second) */
struct parked *net_unpark(int index, int v6, const uint8_t *hop);      /* the first one waiting for hop, the caller's to free */
int net_dev_queue(struct netdev *d, const uint8_t *frame, size_t len);
/* a namespace's own: made with it, and what is left of it cleared away */
struct netif *net_nif(void);     /* the namespace's at hand */
int net_ns_new(struct ns *n);
void net_ns_dying(struct ns *n);  /* nobody is in it any more: gone soon (ns.c) */
void fib_ns_gone(struct netif *f, struct ns *n);
void frag_ns_gone(struct ns *n);
void tcp_ns_gone(struct ns *n);
void ip6_ns_gone(struct ns *n);
/* bridges (net/bridge.c): a new one named name; 0 or a negative errno */
int br_add(const char *name, struct netdev **out);
int br_del(struct netdev *br);
int br_enslave(struct netdev *br, struct netdev *port);
int br_release(struct netdev *port);
void br_rx(struct netdev *port, const uint8_t *frame, size_t len);
void br_dev_gone(struct netdev *d);
void br_timer(void);
#define BR_ATTRS 10
extern const char *const br_attr_names[BR_ATTRS];
uint64_t *br_attr(int index, int which);
int br_attr_ok(int which, uint64_t v);      /* may it be set so: 0, -EOPNOTSUPP */
void netdev_free(struct netdev *d);
/* of the namespace at hand (netdev_any: of any) */
struct netdev *netdev_any(int index);
struct netdev *netdev_by_index(int index);
struct netdev *netdev_by_name(const char *name);
/* a name asked for (TUNSETIFF, a rename): checked as Linux does (not
   empty, no '/', ':' or space, not "." or ".."), and one ending in %d
   given the lowest number free; 0 or -EINVAL / -ENFILE. Whether another
   interface has it already is the caller's to check. */
int netdev_name(const char *want, char out[16]);
int netdev_count(void);
/* the interface a packet to dst leaves by and the next hop on it (dst,
   or the gateway); 0: no route */
struct netdev *net_route(uint32_t dst, uint32_t *hop);

/* policy routing (net/fib.c) */
enum { RTN_UNICAST = 1, RTN_BLACKHOLE = 6, RTN_UNREACHABLE = 7, RTN_PROHIBIT = 8, RTN_THROW = 9 };
enum { FR_TO_TBL = 1, FR_BLACKHOLE = 6, FR_UNREACHABLE = 7, FR_PROHIBIT = 8 };
enum { FRH_PRIO = 1, FRH_TABLE = 2, FRH_MARK = 4, FRH_ACTION = 8, FRH_SUPPRESS = 16 };
struct fib_route {
    uint8_t used, plen, type, scope, protocol;
    uint32_t dst, gw, prefsrc, table, metric;
    uint32_t nh_id;                     /* the nexthop object it names, or 0 */
    uint8_t hops;                       /* its TTL for what names none */
    uint16_t mtu, advmss;               /* its metrics; 0: the interface's */
    int oif;
    struct ns *net;                     /* the namespace whose route it is (fib_route_add fills it in) */
};
/* a nexthop object (net/nexthop.c) */
struct nexthop {
    struct nexthop *next;
    struct ns *net;
    uint32_t id;
    uint8_t family, protocol, blackhole, onlink;
    int oif;
    uint8_t gw[16];                     /* IPv4's in the first four bytes; 0: none */
};
struct nexthop *nh_find(uint32_t id);
struct nexthop *nh_after(uint32_t id);
int nh_set(struct nexthop *u, int create, int excl, int replace);
void nh_del(struct nexthop *n);
void nh_dev_gone(int index);
void nh_ns_gone(struct ns *net);
/* the routes that name it: any? changed as it is now, or (gone) deleted */
int fib_nh_used(uint32_t id), ip6_nh_used(uint32_t id);
void fib_nh_changed(const struct nexthop *n, int gone), ip6_nh_changed(const struct nexthop *n, int gone);
void nl_nexthop_notice(const struct nexthop *n, int gone);
struct fib_rule {
    uint8_t used, protocol;
    uint32_t prio, table;
    uint8_t action, invert;
    uint32_t fwmark, fwmask;
    int suppress_plen;                  /* -1: none */
    /* what else a packet must have; 0 or "": anything */
    uint8_t src[16], dst[16];           /* IPv4's in the first four bytes */
    uint8_t src_len, dst_len, tos, proto;
    char iif[16], oif[16];              /* by name: the interface may come later */
    uint16_t sport[2], dport[2];        /* first and last */
    uint8_t has_uid;
    uint32_t uid[2];
};
/* the packet a route is asked for, for the rules beside its destination:
   set around a send or a lookup, 0 else (net/fib.c: net_flow_of) */
extern struct net_flow {
    uint8_t src[16];                    /* 0: not chosen yet */
    int iif;                            /* 0: from this host */
    uint32_t uid;                       /* the socket's */
    uint8_t proto, tos;
    uint8_t nosrc;                      /* the socket has none of its own: src stays 0 (as Linux's lookup) */
    uint16_t sport, dport;
} net_fl;
void net_flow_of(const uint8_t *src, int six, uint8_t proto, uint8_t tos, const uint8_t *l4, size_t len);
int fib_rule_match(const struct fib_rule *u, const uint8_t *dst, int six, int oif);
extern uint32_t net_tx_mark;
struct cgroup;
/* the sender's wishes for the packet ip_send or ip6_send makes next: TTL (0:
   the default) and TOS, taken once; the interface it must leave by (0: the
   routes say), until ip_send ends */
extern struct net_tx_opt { uint8_t ttl, tos; int oif; } net_tx_opt;
/* IPv4 multicast (net/igmp.c): a socket here joined g on interface iif
   (lo's 1: on any); a report or a leave sent; a query answered */
int mc4_joined(uint32_t g, int iif);
void igmp_tell(uint32_t g, int index, int leave);
void igmp_rx(uint32_t dst, const uint8_t *m, size_t len, int iif);
extern int net_mc_noloop;               /* the sender's IP_MULTICAST_LOOP (or IPv6's) is off */
extern struct cgroup *net_tx_cg;        /* the sending socket's cgroup, around ip_send: for its one packet */
extern struct rx_pkt { const uint8_t *p; size_t len; int iif; } net_rx_pkt;     /* the packet being given to sockets */
int cg_out(const uint8_t *pkt, size_t len, int ifindex);   /* the cgroups' packet programs: may it go? */
int cg_in(struct cgroup *cg);           /* may a socket of cg's have net_rx_pkt? */
struct netdev *fib_lookup(uint32_t dst, uint32_t *hop);
int fib_route_add(const struct fib_route *r, int replace, int excl);
int fib_route_del(const struct fib_route *r, int any_metric);
const struct fib_route *fib_route_at(int i);
void fib_dev_gone(int index);
int fib_rule_add(const struct fib_rule *u, int excl, int six);   /* six: IPv6's rules */
int fib_rule_del(const struct fib_rule *u, unsigned has, int six);
const struct fib_rule *fib_rule_at(int i, int six);
/* the longest frame an MTU allows: a tag is beside it */
static inline size_t eth_max(const uint8_t *frame, int mtu)
{
    int t = frame[12] << 8 | frame[13];
    return ETH_HLEN + (size_t)mtu + (t == 0x8100 || t == 0x88A8 ? VLAN_HLEN : 0);
}
#define NETDEV_MTU(d) ((d) && (d)->mtu ? (d)->mtu : ETH_MTU)   /* (a VPN's is less: wg 1420, tailscale 1280) */
/* the source address the last net_route's route names (its own, or its
   subnet's address), or 0 */
int net_noroute(void);          /* the error of a lookup that gave none: an unreachable, prohibit or blackhole route's, else ENETUNREACH */
extern uint32_t net_route_src;
extern int net_route_mtu, net_route_advmss, net_route_hops;     /* the last route looked up (IPv4 or IPv6): its metrics, or 0 */
int route_mtu(const struct netdev *d);  /* d's MTU, or that route's if less */
void fib_addr_gone(uint32_t ip);        /* no more ours: the routes that send from it go */
/* an interface's IPv4 addresses (net/addr4.c); index 1: lo's others */
struct ip4a **ip4_list(int index);
int ip4_add(int index, const struct ip4a *n, int excl, int replace);
void ip4_del(int index, struct ip4a *a);
void ip4_flush(int index);
void ip4_renamed(struct netdev *d);
void ip4_timer(void);
int ip4_plen(uint32_t mask);
uint32_t ip4_mask(int plen);
int ip4_in(const struct ip4a *a, uint32_t dst);
int ip4_routed(const struct ip4a *a);
const struct ip4a *ip4_subnet(const struct netdev *d, uint32_t dst);
int ip4_has(const struct netdev *d, uint32_t ip);
uint32_t ip4_primary(const struct netdev *d, uint32_t ip);
int ip4_bcast(const struct netdev *d, uint32_t dst);
int ip4_lo_has(uint32_t ip);
uint32_t ip4_src(const struct netdev *d, uint32_t hop);
void nl_addr4_notice(int index, const struct ip4a *a, int gone);     /* told to rtnetlink's listeners (netlink.c) */
/* the interface with address ip (up or not), or 0 */
struct netdev *net_addr_dev(uint32_t ip);
/* ip is this host's: an interface's address, or 127/8 when lo has one */
int net_is_ours(uint32_t ip);
/* this host's address toward dst: 127.0.0.1, dst itself, or the outgoing
   interface's; 0: none */
uint32_t net_src_for(uint32_t dst);

/* the drivers: each makes a netdev (netdev_new) for each card it found */
#ifdef CONFIG_VIRTIO
int virtio_net_init(void);
#else
static inline int virtio_net_init(void) { return -1; }   /* (no such card) */
#endif
#ifdef CONFIG_E1000
int e1000_init(void);
#else
static inline int e1000_init(void) { return -1; }   /* (no such card) */
#endif

/* the stack (net.c) */
void net_init(void);
void net_ip_param(const char *v);          /* ip=V on the command line, for net_init */
struct ns;
void net_loop_defer(int on);           /* 1: loopback delivery waits; 0: and now runs (nested) */
int net_is_broadcast(uint32_t dst);     /* 255.255.255.255 or an interface's broadcast */
extern struct ns *net_ctx;                              /* the work's namespace (net.c) */
struct ns *net_now(void);                               /* ... or the caller's */
int net_in_first(void);                                 /* the work is in the first namespace */
struct netif *net_nif_of(struct ns *n);
int *lo_up_of(struct ns *n), *lo_addr_of(struct ns *n); /* a namespace's loopback */
int loopback_ok(void);                                   /* lo is up, with 127.0.0.1 */
void lo_set_up(int up);
void net_rx(struct netdev *d, const uint8_t *frame, size_t len);    /* from the driver */
void net_rx_l3(struct netdev *d, const uint8_t *pkt, size_t len);   /* an l3 interface's IPv4 packet */
#define IP_FILTERED (-1000)            /* ip_send's: the packet filter dropped it (net/nft.c) */
int ping_group_ok(void);                /* the caller's groups in it: may open a ping socket */
void net_rx_ip_local(const uint8_t *pkt, size_t len, int iif);   /* an IPv4 packet for us, in on interface iif (lo: 1) */
/* addresses in host order; src 0: the interface's (or 127.0.0.1 to loopback) */
int ip_send(uint32_t src, uint32_t dst, uint8_t proto, const void *payload, size_t len);
int ip_send_in(uint32_t src, uint32_t dst, uint8_t proto, uint8_t *seg, size_t len);     /* (20 bytes' room before seg) */
/* a keyed hash (SipHash, a secret made at boot) of three words */
uint64_t net_hash(uint64_t a, uint64_t b, uint64_t c);
/* a token bucket: per_sec a second, at most burst at once; 1: go ahead */
struct net_rate {
    uint64_t at;
    uint32_t tokens;
};
int net_rate_ok(struct net_rate *r, uint32_t per_sec, uint32_t burst);
uint16_t inet_checksum(const void *data, size_t len, uint32_t initial);
uint32_t pseudo_sum(uint32_t src, uint32_t dst, uint8_t proto, uint16_t len);
void net_timer(void);                                    /* every tick */
int eth_output(struct netdev *d, const uint8_t *frame, size_t len);  /* a whole frame, to the card */
/* a whole IPv4 packet (IP_HDRINCL): length, checksum and a 0 id or source
   are filled in; it goes to its header's destination, else dst */
int ip_send_packet(uint8_t *pkt, size_t len, uint32_t dst);

/* /dev/net/tun (tun.c) */
struct file;
void tun_make_node(void);                                /* main.c, once /dev is there */
int tun_open(struct file **out, int flags);
void tun_close(struct file *f);
long tun_read(struct file *f, void *buf, uint64_t n);
long tun_write(struct file *f, const void *buf, uint64_t n);
long tun_ioctl(struct file *f, uint64_t req, unsigned long arg);
int tun_poll(struct file *f);
int tun_is(const struct netdev *d);
int tun_del(struct netdev *d);                           /* ip link del */
long long tun_attr(const struct netdev *d, int which);   /* tun_flags, owner, group (0..2) */

/* UDP and TCP (udp.c, tcp.c), called by the stack */
int udp_rx(uint32_t src, uint32_t dst, const uint8_t *seg, size_t len);     /* 1: a socket took it */
/* an ICMP error (unreachable, time exceeded, parameter problem) about a datagram of ours: to its socket;
   from: its sender (host order), msg: the ICMP message (its header, then the quoted IP packet) */
void icmp_err_rx(uint32_t from, const uint8_t *msg, size_t len);
int arp_entry(int i, int *index, uint32_t *ip, uint8_t *mac, int *state);  /* host order ip; -1: past the end, 0: unused */
void tcp_icmp_err(uint32_t lip, uint16_t lport, uint32_t rip, uint16_t rport, int err, int fatal);
void tcp_rx(uint32_t src, uint32_t dst, const uint8_t *seg, size_t len);
void icmp_rx_reply(uint32_t src, const uint8_t *msg, size_t len);
void tcp_timer(void);

/* ---- IPv6 (ipv6.c, ticket 0165); addresses as 16 bytes, network order ---- */
extern const uint8_t in6_any[16], in6_loopback[16];
int in6_eq(const uint8_t *a, const uint8_t *b);
int in6_is_any(const uint8_t *a);
int in6_is_ll(const uint8_t *a);        /* fe80::/10 */
int in6_is_mc(const uint8_t *a);        /* ff00::/8 */
int in6_is_v4mapped(const uint8_t *a);  /* ::ffff:a.b.c.d */
struct ip6_addr_info {
    int index;
    uint8_t a[16];
    uint8_t plen, flags, scope;         /* IFA_F_*, RT_SCOPE_* */
    uint32_t valid, pref;               /* seconds left; 0xFFFFFFFF: forever */
};
struct ip6_route_info {
    uint8_t plen, type, protocol;
    int index;
    uint8_t dst[16], gw[16];
    uint32_t metric, table, expires;    /* expires: seconds; 0 never */
    uint8_t src[16];                    /* the source for what goes by it; 0: chosen */
    uint32_t nh_id;
    uint8_t hops;
    uint16_t mtu, advmss;
};
void nl_addr6_notice(const struct ip6_addr_info *x, int gone);      /* told to rtnetlink's listeners */
void nl_route6_notice(const struct ip6_route_info *r, int gone);
int ip6_addr_at(int i, struct ip6_addr_info *out);     /* -1 past the end, 0 unused, 1 */
int ip6_addr_add(int index, const uint8_t *a, int plen, int flags, uint32_t valid, uint32_t pref);
int ip6_addr_del(int index, const uint8_t *a, int plen);        /* plen -1: any */
int ip6_addr_on(int index, const uint8_t *a);   /* interface index has it */
int ip6_is_ours(const uint8_t *a);
int ip6_src_for(const uint8_t *dst, int oif, uint8_t *src);     /* 1: found */
struct netdev *ip6_route(const uint8_t *dst, int oif, uint8_t *hop, int *err);
int ip6_route_add(const struct ip6_route_info *r, int replace, int excl);
int ip6_route_del(const struct ip6_route_info *r);
int ip6_route_at(int i, struct ip6_route_info *out);
int ip6_neigh_at(int i, int *index, uint8_t *a, uint8_t *mac, int *state);
uint32_t pseudo6_sum(const uint8_t *src, const uint8_t *dst, uint8_t nh, uint32_t len);
/* a payload to dst (src 0 or ::: chosen); hlim 0: the default; oif: a link's address's interface */
int ip6_send(const uint8_t *src, const uint8_t *dst, int oif, uint8_t nh, int hlim, const void *payload, size_t len);
int ip6_output(uint8_t *pkt, size_t len, int oif);      /* a whole packet */
void icmp6_error(const uint8_t *pkt, size_t len, int iif, uint8_t type, uint8_t code, uint32_t info);
void ip6_rx_wire(struct netdev *d, const uint8_t *pkt, size_t len);
void ip6_rx_local(struct netdev *d, const uint8_t *pkt, size_t len, int iif);
void ip6_timer(void);
void ip6_dev_gone(int index);
int ip6_hops(const uint8_t *dst, int oif);       /* the hop limit a packet to dst gets (:: : no route, conf/all's) */
void ip6_disable(struct netdev *d, int off);    /* disable_ipv6 written */
void ip6_addr_gen(struct netdev *d, int mode);  /* addr_gen_mode written */
/* net.c's, for ipv6.c: a frame out (mac 0 on an l3 interface), the loop queue */
int net_eth_send(struct netdev *d, const uint8_t *mac, uint16_t type, const void *payload, size_t len);
int net_loop_send(const uint8_t *pkt, size_t len);
extern uint8_t *net_tx_own;             /* the packet being sent may keep its buffer (net.c) */
int ip6_send_in(const uint8_t *src, const uint8_t *dst, int oif, uint8_t nh, int hlim, uint8_t *seg, size_t len);
/* the upper layers' (socket.c, tcp.c): pkt is the whole packet, l4 its upper-layer part */
int udp6_rx(const uint8_t *pkt, const uint8_t *l4, size_t len, int iif);     /* 1: a socket took it */
void tcp6_rx(const uint8_t *pkt, const uint8_t *l4, size_t len, int iif);
int raw6_rx(const uint8_t *pkt, size_t len, uint8_t nh, const uint8_t *l4, size_t l4len);
void icmp6_raw_rx(const uint8_t *pkt, const uint8_t *m, size_t len);
void ip6_err_rx(const uint8_t *from, const uint8_t *msg, size_t len);
int sock6_mc_joined(const uint8_t *g, int iif);
int ip6_pmtu(const uint8_t *dst);
extern int ip6_dontfrag;                /* (set around a sender's send, as net_tx_mark) */
extern int ip_dontfrag;
/* net/frag.c: a fragment in; the packet whole (kmalloc'd, *out) when it is */
long frag_in(int v6, const uint8_t *src, const uint8_t *dst, uint32_t id, uint8_t proto, const uint8_t *head,
             size_t hlen, size_t off, int more, const uint8_t *data, size_t n, uint8_t **out);       /* a Packet Too Big's MTU toward dst, or 0 */
void ip6_pmtu_set(const uint8_t *dst, uint32_t mtu);  /* a socket joined group g on iif (1, lo: on any) */

#endif

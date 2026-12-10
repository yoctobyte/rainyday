/* NOT: the host's IPv4 network as TDI's queries want it (ticket 0091: ipconfig, route, netstat, arp through
   ReactOS's unmodified iphlpapi): a snapshot taken from Linux's netlink (links, addresses, routes, neighbours)
   and /proc/net (TCP and UDP endpoints, interface counters). Rainyday's kernel and Linux answer alike.
   nt_afd.c's \Device\Tcp turns it into the tcpip driver's tables. */
#define _GNU_SOURCE
#include <errno.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "not.h"

/* netlink, spelled out (no linux/ headers where NOT is built by pxx) */
struct nlh { uint32_t len; uint16_t type, flags; uint32_t seq, pid; };
struct rta { uint16_t len, type; };
#define NLM_F_REQUEST 1
#define NLM_F_DUMP 0x300
#define NLMSG_DONE 3
#define NLMSG_ERROR 2
#define RTM_NEWLINK 16
#define RTM_GETLINK 18
#define RTM_NEWADDR 20
#define RTM_GETADDR 22
#define RTM_NEWROUTE 24
#define RTM_GETROUTE 26
#define RTM_NEWNEIGH 28
#define RTM_GETNEIGH 30
#define AF_NETLINK_ 16
#define NETLINK_ROUTE_ 0
#define ALIGN4(n) (((n) + 3u) & ~3u)

static struct ipinfo snap;
static uint64_t snap_at;

static uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

static struct ipif *if_by_index(struct ipinfo *s, int index)
{
    for (int i = 0; i < s->nif; i++)
        if (s->ifs[i].index == index)
            return &s->ifs[i];
    return 0;
}

/* one dump: each message of the type wanted to fn */
static void dump(int fd, uint16_t type, uint8_t family, void (*fn)(struct ipinfo *, const uint8_t *, uint32_t, uint16_t))
{
    struct { struct nlh h; uint8_t body[16]; } q;
    static uint32_t seq;
    memset(&q, 0, sizeof q);
    q.h.len = sizeof q.h + 16;      /* (ifinfomsg 16; ifaddrmsg 8, rtmsg 12, ndmsg 12: the first byte the family) */
    q.h.type = type, q.h.flags = NLM_F_REQUEST | NLM_F_DUMP, q.h.seq = ++seq;
    q.body[0] = family;
    if (send(fd, &q, q.h.len, 0) != (ssize_t)q.h.len)
        return;
    static uint8_t b[65536];
    for (;;) {
        ssize_t n = recv(fd, b, sizeof b, 0);
        if (n <= 0)
            return;
        for (uint32_t at = 0; at + sizeof(struct nlh) <= (uint32_t)n;) {
            struct nlh h;
            memcpy(&h, b + at, sizeof h);
            if (h.len < sizeof h || at + h.len > (uint32_t)n)
                return;
            if (h.type == NLMSG_DONE || h.type == NLMSG_ERROR)
                return;
            fn(&snap, b + at + sizeof h, h.len - (uint32_t)sizeof h, h.type);
            at += ALIGN4(h.len);
        }
    }
}

/* the attributes after a fixed header of n bytes: each (type, data, length) to at[type] (types under 32) */
static void attrs(const uint8_t *m, uint32_t len, uint32_t fixed, const uint8_t *at[32], uint16_t al[32])
{
    memset(at, 0, 32 * sizeof *at);
    for (uint32_t o = fixed; o + sizeof(struct rta) <= len;) {
        struct rta r;
        memcpy(&r, m + o, sizeof r);
        if (r.len < sizeof r || o + r.len > len)
            break;
        if (r.type < 32)
            at[r.type] = m + o + sizeof r, al[r.type] = (uint16_t)(r.len - sizeof r);
        o += ALIGN4(r.len);
    }
}

static void on_link(struct ipinfo *s, const uint8_t *m, uint32_t len, uint16_t type)
{
    if (type != RTM_NEWLINK || len < 16 || s->nif >= IPINFO_MAXIF)
        return;
    int32_t index;
    uint16_t lt;
    uint32_t flags;
    memcpy(&lt, m + 2, 2), memcpy(&index, m + 4, 4), memcpy(&flags, m + 8, 4);
    const uint8_t *at[32];
    uint16_t al[32];
    attrs(m, len, 16, at, al);
    struct ipif *f = &s->ifs[s->nif++];
    memset(f, 0, sizeof *f);
    f->index = index, f->flags = flags, f->arptype = lt;
    if (at[3])                          /* IFLA_IFNAME */
        snprintf(f->name, sizeof f->name, "%.*s", (int)al[3], (const char *)at[3]);
    if (at[4] && al[4] >= 4)            /* IFLA_MTU */
        memcpy(&f->mtu, at[4], 4);
    if (at[1] && al[1] <= sizeof f->mac)    /* IFLA_ADDRESS */
        memcpy(f->mac, at[1], al[1]), f->maclen = al[1];
}

static void on_addr(struct ipinfo *s, const uint8_t *m, uint32_t len, uint16_t type)
{
    if (type != RTM_NEWADDR || len < 8 || m[0] != AF_INET || s->naddr >= IPINFO_MAXADDR)
        return;
    int32_t index;
    memcpy(&index, m + 4, 4);
    const uint8_t *at[32];
    uint16_t al[32];
    attrs(m, len, 8, at, al);
    const uint8_t *a = at[2] ? at[2] : at[1];   /* IFA_LOCAL, else IFA_ADDRESS */
    if (!a)
        return;
    struct ipaddr *x = &s->addrs[s->naddr++];
    memset(x, 0, sizeof x[0]);
    x->index = index;
    memcpy(&x->addr, a, 4);
    x->mask = m[1] ? htonl(~0u << (32 - m[1])) : 0;
    if (at[4] && al[4] >= 4)            /* IFA_BROADCAST */
        memcpy(&x->bcast, at[4], 4);
    else
        x->bcast = (x->addr & x->mask) | ~x->mask;
}

static void on_route(struct ipinfo *s, const uint8_t *m, uint32_t len, uint16_t type)
{
    if (type != RTM_NEWROUTE || len < 12 || m[0] != AF_INET || s->nroute >= IPINFO_MAXROUTE)
        return;
    if (m[4] != 254 /* RT_TABLE_MAIN */ && m[4] != 255 /* RT_TABLE_LOCAL */)
        return;
    const uint8_t *at[32];
    uint16_t al[32];
    attrs(m, len, 12, at, al);
    struct iproute *r = &s->routes[s->nroute++];
    memset(r, 0, sizeof r[0]);
    r->mask = m[1] ? htonl(~0u << (32 - m[1])) : 0;
    r->type = m[7], r->proto = m[5], r->local = m[4] == 255;
    if (at[1] && al[1] >= 4)            /* RTA_DST */
        memcpy(&r->dest, at[1], 4);
    if (at[5] && al[5] >= 4)            /* RTA_GATEWAY */
        memcpy(&r->gw, at[5], 4);
    if (at[4] && al[4] >= 4)            /* RTA_OIF */
        memcpy(&r->index, at[4], 4);
    if (at[6] && al[6] >= 4)            /* RTA_PRIORITY */
        memcpy(&r->metric, at[6], 4);
}

static void on_neigh(struct ipinfo *s, const uint8_t *m, uint32_t len, uint16_t type)
{
    if (type != RTM_NEWNEIGH || len < 12 || m[0] != AF_INET || s->nneigh >= IPINFO_MAXNEIGH)
        return;
    int32_t index;
    uint16_t state;
    memcpy(&index, m + 4, 4), memcpy(&state, m + 8, 2);
    const uint8_t *at[32];
    uint16_t al[32];
    attrs(m, len, 12, at, al);
    if (!at[1] || al[1] < 4)            /* NDA_DST */
        return;
    struct ipneigh *n = &s->neighs[s->nneigh++];
    memset(n, 0, sizeof n[0]);
    n->index = index, n->state = state;
    memcpy(&n->addr, at[1], 4);
    if (at[2] && al[2] <= sizeof n->mac)    /* NDA_LLADDR */
        memcpy(n->mac, at[2], al[2]), n->maclen = al[2];
}

/* /proc/net/tcp and udp: "sl local_address rem_address st ...", addresses as hex (network order as read
   by the host's endianness) and ports hex */
static void read_conns(struct ipinfo *s, const char *path, int udp)
{
    FILE *f = fopen(path, "r");
    char l[512];
    if (!f)
        return;
    if (!fgets(l, sizeof l, f)) {       /* (the heading) */
        fclose(f);
        return;
    }
    while (fgets(l, sizeof l, f) && s->nconn < IPINFO_MAXCONN) {
        unsigned la, lp, ra, rp, st;
        if (sscanf(l, " %*u: %x:%x %x:%x %x", &la, &lp, &ra, &rp, &st) != 5)
            continue;
        struct ipconn *c = &s->conns[s->nconn++];
        c->udp = udp, c->laddr = la, c->lport = (uint16_t)lp, c->raddr = ra, c->rport = (uint16_t)rp, c->state = (int)st;
    }
    fclose(f);
}

/* /proc/net/dev: "  name: rx bytes packets errs drop fifo frame compressed multicast tx bytes packets errs drop ..." */
static void read_counters(struct ipinfo *s)
{
    FILE *f = fopen("/proc/net/dev", "r");
    char l[512];
    if (!f)
        return;
    while (fgets(l, sizeof l, f)) {
        char *colon = strchr(l, ':'), *nm = l;
        if (!colon)
            continue;
        *colon = 0;
        while (*nm == ' ')
            nm++;
        unsigned long long v[16] = { 0 };
        if (sscanf(colon + 1, "%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3],
                   &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11]) < 12)
            continue;
        for (int i = 0; i < s->nif; i++)
            if (!strcmp(s->ifs[i].name, nm)) {
                struct ipif *x = &s->ifs[i];
                x->rx_bytes = v[0], x->rx_packets = v[1], x->rx_errs = v[2], x->rx_drop = v[3], x->rx_mcast = v[7];
                x->tx_bytes = v[8], x->tx_packets = v[9], x->tx_errs = v[10], x->tx_drop = v[11];
            }
    }
    fclose(f);
}

/* the snapshot: taken again when older than a second (a program's queries one after another see one state) */
const struct ipinfo *ipinfo_get(void)
{
    uint64_t t = now_ms();
    if (snap_at && t - snap_at < 1000)
        return &snap;
    memset(&snap, 0, sizeof snap);
    snap_at = t;
    int fd = socket(AF_NETLINK_, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE_);
    if (fd >= 0) {
        struct timeval tv = { 1, 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        dump(fd, RTM_GETLINK, AF_UNSPEC, on_link);
        dump(fd, RTM_GETADDR, AF_INET, on_addr);
        dump(fd, RTM_GETROUTE, AF_INET, on_route);
        dump(fd, RTM_GETNEIGH, AF_INET, on_neigh);
        close(fd);
    } else if (verbose)
        fprintf(stderr, "not: ipinfo: no netlink: %s\n", strerror(errno));
    read_counters(&snap);
    read_conns(&snap, "/proc/net/tcp", 0);
    read_conns(&snap, "/proc/net/udp", 1);
    for (int i = 0; i < snap.nroute; i++)     /* (a route without an interface: the one its gateway is on) */
        if (!snap.routes[i].index)
            for (int j = 0; j < snap.naddr; j++)
                if (((snap.addrs[j].addr ^ snap.routes[i].gw) & snap.addrs[j].mask) == 0)
                    snap.routes[i].index = snap.addrs[j].index;
    (void)if_by_index;
    if (verbose)
        fprintf(stderr, "not: ipinfo: %d interfaces, %d addresses, %d routes, %d neighbours, %d endpoints\n", snap.nif,
                snap.naddr, snap.nroute, snap.nneigh, snap.nconn);
    return &snap;
}

/* the interfaces NT is shown: those with an IPv4 address, in Linux's order (lo first); their positions in ifs[]
   to out. Each is one IF, AT and CL_NL entity of that instance number (iphlpapi pairs the n-th IF with the
   n-th CL_NL, by an address of the IF's index) */
int ipinfo_shown(const struct ipinfo *s, int out[IPINFO_MAXIF])
{
    int n = 0;
    for (int i = 0; i < s->nif; i++)
        for (int j = 0; j < s->naddr; j++)
            if (s->addrs[j].index == s->ifs[i].index) {
                out[n++] = i;
                break;
            }
    return n;
}

/* an interface's name for NT (the IFEntry's description, the adapter's name, its registry keys): loopback's
   "Loopback", as tcpip's; another's a GUID made from its Linux name and its MAC, the same each start */
void ipinfo_adapter(const struct ipif *f, char out[40])
{
    if (f->arptype == 772) {            /* ARPHRD_LOOPBACK */
        strcpy(out, "Loopback");
        return;
    }
    uint32_t h = 2166136261u;
    for (const char *p = f->name; *p; p++)
        h = (h ^ (uint8_t)*p) * 16777619u;
    uint64_t m = 0;
    for (int i = 0; i < f->maclen && i < 6; i++)
        m = m << 8 | f->mac[i];
    if (!m)
        m = (uint64_t)h * 2654435761u & 0xFFFFFFFFFFFFull;
    snprintf(out, 40, "{%08X-4E4F-4E4F-%04X-%012llX}", h, (unsigned)(f->index & 0xFFFF), (unsigned long long)m);
}

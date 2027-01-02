/* Rainyday: sockets. AF_INET stream (TCP), datagram (UDP) and ICMP echo
   sockets (SOCK_DGRAM with IPPROTO_ICMP, for ping), and the socket
   syscalls. Raw IP and packet sockets are in packet.c. */
#include <stdint.h>
#include "asm/layout.h"
#ifdef ARCH_OWN_ABI
#include "asm/abi.h"
#endif
#include "../cgroup.h"
#include "../ownabi.h"
#include "net.h"
#include "socket.h"
#include "../landlock.h"
#include "../fs.h"
#include "../proc.h"
#include "../ns.h"

#define NL_FAMILY (CPU_BIG_ENDIAN ? AF_NETLINK << 16 : AF_NETLINK)      /* struct sockaddr_nl's first word: the family, 16 bits, and padding */
#include "../cred.h"
#include "../errno.h"
#include "../uaccess.h"
#include "../uabi.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"

static void tx_begin(struct socket *s, int six);
static void tx_end(void);

static struct socket *sockets;

struct socket *sock_first(void)
{
    return sockets;
}

struct socket *sock_new(int type, int proto)
{
    struct socket *s = kzalloc(sizeof *s);
    if (!s)
        return 0;
    s->id = anon_ino_next();
    s->domain = AF_INET;
    s->type = type;
    s->proto = proto;
    s->net = net_now();
    anon_own_init(&s->own, 0777);
    net_hold(s->net);
    s->cg = cgroup_hold(cgroup_current());
    s->uid = current ? current->fsuid : 0;
    s->next = sockets;
    sockets = s;
    return s;
}

void sock_close(struct socket *s)
{
    if (s->lock_ip) {
        lock_socket_gone(s->lock_ip);
        s->lock_ip = 0;
    }
    if (s->domain == AF_UNIX) {
        unix_close(s);
        return;
    }
    if (s->type == SOCK_STREAM)
        tcp_close(s);
    while (s->rq_head) {
        struct dgram *d = s->rq_head;
        s->rq_head = d->next;
        kfree(d);
    }
    while (s->eq_head) {
        struct errq *e = s->eq_head;
        s->eq_head = e->next;
        kfree(e);
    }
    kfree(s->filter);
    if (s->domain == AF_PACKET) {
        packet_ring_free(s);
        packet_gone();
    }
    for (struct socket **pp = &sockets; *pp; pp = &(*pp)->next)
        if (*pp == s) {
            *pp = s->next;
            break;
        }
    mc4_leave_all(s);
    net_put(s->net);
    cgroup_put(s->cg);
    kfree(s);
}

/* a datagram socket without a port gets one; none free: EAGAIN, as Linux */
static int autoport(struct socket *s)
{
    if (!s->lport)
        s->lport = ephemeral_port(SOCK_DGRAM);
    return s->lport ? 0 : -EAGAIN;
}

/* one sleep of a loop that looks at what it waits for: 0 to look again,
   -EAGAIN after the socket's time, -EINTR with a signal pending before the
   sleep. One that ends the sleep is 0 at first: what came with it is found
   by the look, as Linux's loops do; with nothing there, the next call says
   -EINTR */
int sock_wait(struct socket *s, void *chan, uint64_t *until, int sends)
{
    uint64_t t = sends ? s->sndtimeo : s->rcvtimeo;
    if (!t) {
        if (signal_pending(current))
            return -EINTR;
        sleep_on(chan);
        return 0;
    }
    if (!*until)
        *until = ticks + t + 1;         /* (the tick that runs is not a whole one) */
    if (ticks >= *until)
        return -EAGAIN;
    if (signal_pending(current)) {
        current->no_restart = 1;        /* (EINTR whatever the handler's SA_RESTART, as Linux: the time would start over) */
        return -EINTR;
    }
    sleep_until(chan, *until);
    return 0;
}

/* ---- datagrams ---- */

/* by bytes: many small ones fit, as on Linux; RQ_MAX of any size unless the program set SO_RCVBUF */
int rq_full(const struct socket *s, size_t len)
{
    return s->rq_count && s->rq_bytes + len + RQ_COST > (s->rcvbuf ? s->rcvbuf : RQ_BYTES) &&
           (s->rcvbuf || s->rq_count >= RQ_MAX);
}

/* a netlink message lost: the next read says ENOBUFS, once, and the program
   asks again (udevd, networkd, tailscaled do); before, nothing told it */
static void nl_overrun(struct socket *s)
{
    if ((!s->nl_lost || s->nl_answer) && !s->nl_quiet) {
        s->err = ENOBUFS;
        wakeup(s);
        sock_poll_wake(s);
    }
    s->nl_lost = !s->nl_quiet;
}

static void rq_took(struct socket *s, const struct dgram *d)
{
    s->rq_count--;
    s->rq_bytes -= (uint64_t)d->len + RQ_COST;
    if (!s->rq_count)
        s->nl_lost = 0;
}

void dgram_deliver(struct socket *s, const struct dgram *meta, const uint8_t *data, size_t len)
{
    int nl = s->domain == AF_NETLINK;
    struct dgram *d = !s->nl_answer && ((nl && s->nl_lost) || rq_full(s, len)) ? 0 : kmalloc(sizeof *d + len);
    if (!d) {
        if (nl)
            nl_overrun(s);
        return;
    }
    memcpy(d, meta, sizeof *d);
    d->next = 0;
    d->len = (uint16_t)len;
    if (s->o.stamp)
        realtime_now(&d->at_sec, &d->at_ns);
    if (s->domain == AF_INET && net_rx_pkt.p) {     /* (what recvmsg can tell of the packet at hand) */
        const uint8_t *p = net_rx_pkt.p;
        d->rx_if = net_rx_pkt.iif;
        if ((p[0] >> 4) == 4) {
            d->rx_tos = p[1], d->rx_ttl = p[8];
            memcpy(d->rx_dst, p + 16, 4);
        } else {
            d->rx_tos = (uint8_t)(p[0] << 4 | p[1] >> 4), d->rx_ttl = p[7];
            memcpy(d->rx_dst, p + 24, 16);
        }
    }
    memcpy(d->data, data, len);
    if (s->rq_tail)
        s->rq_tail->next = d;
    else
        s->rq_head = d;
    s->rq_tail = d;
    s->rq_count++;
    s->rq_bytes += (uint64_t)d->len + RQ_COST;
    wakeup(s);
    sock_poll_wake(s);
}

void nl_broadcast(int proto, uint32_t groups, const void *buf, size_t len, uint32_t port, int pid,
                  uint32_t uid, uint32_t gid)
{
    struct dgram meta;
    memset(&meta, 0, sizeof meta);
    meta.nl_port = port;
    meta.cr_pid = pid;
    meta.cr_uid = uid;
    meta.cr_gid = gid;
    if (len > 0xFFFF)
        return;
    for (struct socket *o = sockets; o; o = o->next)
        if (o->domain == AF_NETLINK && o->proto == proto && (o->nl_groups & groups) &&
            ((proto != NETLINK_ROUTE && (proto != NETLINK_KOBJECT_UEVENT || !port)) || o->net == net_now())) {
            /* (the kernel's uevents: everyone's; a process's, and rtnetlink, its namespace's only:
               a sandbox's forged ones reached the host's, as uid 0, the second audit) */
            meta.nl_groups = o->nl_groups & groups & -(o->nl_groups & groups);   /* (the lowest it matched) */
            dgram_deliver(o, &meta, buf, len);
        }
}

/* NETLINK_USERSOCK, as Linux's: messages between programs, to one socket
   by its port or to the groups named, within the sender's network
   namespace; the kernel (port 0) takes none (ECONNREFUSED: after the
   groups have it, as Linux's netlink_sendmsg unicasts to the port named
   after its broadcast). Anyone may open one and send to a port; groups,
   joined or sent to, are CAP_NET_ADMIN's (Linux's USERSOCK has no
   NONROOT flags). systemd's test-resolved-link opens one (as a netlink of
   family AF_INET, 2). */
static long usersock_send(struct socket *s, const char *b, uint64_t n, uint64_t addr, uint64_t alen,
                          const struct unix_cred *cr)
{
    uint32_t sa[3];
    if (!addr || alen < 12 || copy_from_user(sa, addr, sizeof sa))
        return -ECONNREFUSED;
    if (sa[2] && !capable(CAP_NET_ADMIN))
        return -EPERM;
    if (n > 0xFFFF)
        return -EMSGSIZE;
    struct dgram meta;
    memset(&meta, 0, sizeof meta);
    meta.nl_port = s->lip;
    meta.cr_pid = cr->pid;
    meta.cr_uid = cr->uid;
    meta.cr_gid = current->gid;
    int found = 0;
    for (struct socket *o = sockets; o; o = o->next) {
        if (o->domain != AF_NETLINK || o->proto != NETLINK_USERSOCK || o->net != net_now())
            continue;
        if (sa[1] && o->lip == sa[1]) {
            meta.nl_groups = 0;
            dgram_deliver(o, &meta, (const uint8_t *)b, n);
            found = 1;
        } else if (o != s && (o->nl_groups & sa[2])) {     /* (not back to the sender, as Linux) */
            meta.nl_groups = o->nl_groups & sa[2] & -(o->nl_groups & sa[2]);
            dgram_deliver(o, &meta, (const uint8_t *)b, n);
        }
    }
    return !found ? -ECONNREFUSED : (long)n;      /* (port 0, the kernel's: nobody) */
}

/* a process's hotplug event (udevd passing on what it made of the
   kernel's): to the groups its address names, or to one socket by its
   port (udevd's manager hands a worker its event so: refused before, each
   handoff had killed the worker and forked another), root's only */
static long uevent_send(struct socket *s, const char *b, uint64_t n, uint64_t addr, uint64_t alen,
                        const struct unix_cred *cr)
{
    uint32_t sa[3];
    if (!addr || alen < 12 || copy_from_user(sa, addr, sizeof sa))
        return -ECONNREFUSED;           /* (to the kernel: it takes none) */
    if (!capable(CAP_NET_ADMIN))
        return -EPERM;
    if (n > 0xFFFF)
        return -EMSGSIZE;               /* (a datagram's most here; to a group it was lost, and said to be sent) */
    if (sa[1] && !sa[2]) {              /* unicast to a process's socket (udevd's manager to a worker) */
        for (struct socket *o = sockets; o; o = o->next)
            if (o->domain == AF_NETLINK && o->proto == NETLINK_KOBJECT_UEVENT && o->lip == sa[1] &&
                o->net == net_now()) {
                struct dgram meta;
                memset(&meta, 0, sizeof meta);
                meta.nl_port = s->lip;  /* (who sent it: the worker trusts only its manager) */
                meta.cr_pid = cr->pid;
                meta.cr_uid = cr->uid;
                meta.cr_gid = current->gid;
                dgram_deliver(o, &meta, (const uint8_t *)b, n);
                return (long)n;
            }
        return -ECONNREFUSED;           /* (nobody at that port) */
    }
    if (!sa[2])
        return -ECONNREFUSED;
    nl_broadcast(NETLINK_KOBJECT_UEVENT, sa[2], b, n, s->lip, current->tgid, current->uid, current->gid);
    return (long)n;
}

/* (whole, however long and whatever is queued: cut at the queue's size, a
   dump had no end, and its reader waited for it for ever. A program that
   goes on asking and does not read is refused: nl_send, NL_UNREAD) */
void nl_answer(struct socket *s, const uint8_t *data, size_t len)
{
    struct dgram meta;
    memset(&meta, 0, sizeof meta);
    s->nl_answer = 1;
    dgram_deliver(s, &meta, data, len);
    s->nl_answer = 0;
}

void udp_deliver(struct socket *s, uint32_t src, uint16_t sport, const uint8_t *data, size_t len)
{
    struct dgram meta;
    memset(&meta, 0, sizeof meta);
    meta.src = src;
    meta.sport = sport;
    dgram_deliver(s, &meta, data, len);
}

struct udp_hdr {
    uint16_t sport, dport, len, sum;
} __attribute__((packed));

/* it takes packets of the interface at hand (SO_BINDTODEVICE) */
static int if_ok(const struct socket *s)
{
    return !s->o.bindif || s->o.bindif == net_rx_pkt.iif;
}

/* a datagram to a group: to a socket that joined it there, and unless
   IP_MULTICAST_ALL is off to one that joined it nowhere */
static int mc4_ok(const struct socket *s, uint32_t g)
{
    int any = 0;
    for (int i = 0; i < 8; i++)
        if (s->mc4[i].g == g) {
            any = 1;
            if (net_rx_pkt.iif == 1 || s->mc4[i].index == net_rx_pkt.iif)
                return 1;
        }
    return !any && !s->o.mcnotall;
}

int sock_shares(const struct socket *a, const struct socket *b)
{
    return a->o.reuseport && b->o.reuseport && a->own.uid == b->own.uid;
}

/* two sockets' interfaces do not exclude each other */
static int ifs_meet(const struct socket *a, const struct socket *b)
{
    return !a->o.bindif || !b->o.bindif || a->o.bindif == b->o.bindif;
}

/* SO_REUSEPORT: of n sockets as good as each other the nth, or not: by the
   sender, so that one peer's datagrams go to one socket */
static int next_takes(uint32_t src, uint16_t sport, uint32_t n)
{
    uint32_t h = (src ^ (uint32_t)sport << 16 ^ sport) * 0x9E3779B1u;
    h ^= h >> 15;
    return (h * (n * 2 + 1) >> 8) % n == 0;
}

int udp_rx(uint32_t src, uint32_t dst, const uint8_t *seg, size_t len)
{
    if (len < sizeof(struct udp_hdr))
        return 1;                       /* (bad ones: taken, no error sent about them) */
    const struct udp_hdr *h = (const struct udp_hdr *)seg;
    size_t ulen = ntohs(h->len);
    if (ulen < sizeof *h || ulen > len)
        return 1;
    /* (not on lo: our own, summed a moment ago; Linux's loopback marks its
       packets CHECKSUM_UNNECESSARY the same way) */
    if (h->sum && net_rx_pkt.iif != 1 && inet_checksum(seg, ulen, pseudo_sum(src, dst, IPPROTO_UDP, (uint16_t)ulen)) != 0)
        return 1;
    uint16_t sport = ntohs(h->sport), dport = ntohs(h->dport);
    /* to the most specific socket: connected to the sender, then bound
       to the address, then any (the newest took it before, whatever it
       was: the audit's UDP port hijack) */
    if ((dst >> 28) == 14) {            /* to every socket on the port that wants the group's */
        for (struct socket *s = sockets; s; s = s->next)
            if (s->domain == AF_INET && s->type == SOCK_DGRAM && s->proto == IPPROTO_UDP && s->lport == dport &&
                s->net == net_now() && !s->ghost && !s->in6 && (!s->lip || s->lip == dst) &&
                !(s->connected && (s->rip != src || s->rport != sport)) && if_ok(s) && mc4_ok(s, dst) && cg_in(s->cg))
                udp_deliver(s, src, sport, seg + sizeof *h, ulen - sizeof *h);
        return 1;
    }
    struct socket *best = 0;
    int best_score = -1;
    uint32_t same = 0;
    for (struct socket *s = sockets; s; s = s->next) {
        if (s->domain != AF_INET || s->type != SOCK_DGRAM || s->proto != IPPROTO_UDP ||
            s->lport != dport || s->net != net_now() || s->ghost || s->in6)
            continue;                   /* (IPV6_V6ONLY's, IPv6 endpoints': no IPv4 for it) */
        if ((s->lip && s->lip != dst) || !if_ok(s))
            continue;
        if (s->connected && (s->rip != src || s->rport != sport))
            continue;
        int score = (s->connected ? 4 : 0) + (s->lip ? 2 : 0) + (s->o.bindif ? 1 : 0);
        if (score > best_score) {
            best = s;
            best_score = score;
            same = 1;
        } else if (score == best_score && sock_shares(s, best) && next_takes(src, sport, ++same)) {
            best = s;
        }
    }
    if (best && cg_in(best->cg))
        udp_deliver(best, src, sport, seg + sizeof *h, ulen - sizeof *h);
    return best != 0;
}

/* what a sendmsg's control messages ask for its one datagram (IP_PKTINFO,
   IP_TTL, IP_TOS and IPv6's; tx_cmsg), and else the socket's options */
static struct { int on; uint32_t src; uint8_t src6[16]; int oif, ttl, tos; } cm_tx;

/* around the send of a packet too big for the stack, in a buffer of its own
   (0: it is not): one to ourselves goes into lo's queue as it is, no copy;
   it is handled after the send is through with it */
static uint8_t *own_begin(uint8_t *own)
{
    uint8_t *was = net_tx_own;
    if (own) {
        net_loop_defer(1);
        net_tx_own = own;
    }
    return was;
}

static void own_end(uint8_t *own, uint8_t *was)
{
    if (!own)
        return;
    if (net_tx_own == own)
        kfree(own);
    net_tx_own = was;
    net_loop_defer(0);
}

static int tx_if(const struct socket *s)
{
    return cm_tx.oif ? cm_tx.oif : s->o.bindif;
}

static int tx_if6(const struct socket *s, const uint8_t *dst)
{
    int i = tx_if(s);
    return i ? i : in6_is_mc(dst) ? s->mcif6 : s->o.ucif6;
}

/* the source address of an IPv6 datagram of s's: 0, or an error */
static long src6_for(struct socket *s, const uint8_t *dst, uint32_t scope, uint8_t *src)
{
    if (cm_tx.on && !in6_is_any(cm_tx.src6))
        memcpy(src, cm_tx.src6, 16);
    else if (!in6_is_any(s->lip6))
        memcpy(src, s->lip6, 16);
    else if (!ip6_src_for(dst, (int)scope, src))
        return in6_is_ll(dst) && !scope ? -EINVAL : -ENETUNREACH;
    return 0;
}

/* ---- UDP and ICMPv6 over IPv6 (0165) ---- */

/* an AF_INET6 socket takes IPv6: its endpoints are IPv6, or it is bound to
   :: (IPV6_V6ONLY or not) and not connected to an IPv4 peer */
static int takes6(struct socket *s)
{
    return s->v6 && (s->in6 || ((s->ghost || !s->lip) && !(s->connected && !s->in6)));
}

static void deliver6(struct socket *s, const uint8_t *src, uint16_t sport, int iif, const uint8_t *data, size_t len)
{
    if (!cg_in(s->cg))
        return;
    struct dgram meta;
    memset(&meta, 0, sizeof meta);
    meta.is6 = 1;
    memcpy(meta.src6, src, 16);
    meta.sport = sport;
    meta.scope6 = in6_is_ll(src) ? (uint32_t)iif : 0;
    dgram_deliver(s, &meta, data, len);
}

static int joined(struct socket *s, const uint8_t *g, int iif)
{
    for (int i = 0; i < 8; i++)
        if (s->mc6[i].used && in6_eq(s->mc6[i].g, g) && (!s->mc6[i].index || iif == 1 || s->mc6[i].index == iif))
            return 1;
    return 0;
}

int sock6_mc_joined(const uint8_t *g, int iif)
{
    for (struct socket *s = sockets; s; s = s->next)
        if (s->domain == AF_INET && s->v6 && s->net == net_now() && joined(s, g, iif))
            return 1;
    return 0;
}

int udp6_rx(const uint8_t *pkt, const uint8_t *seg, size_t len, int iif)
{
    const uint8_t *src = pkt + 8, *dst = pkt + 24;
    if (len < sizeof(struct udp_hdr))
        return 1;
    const struct udp_hdr *h = (const struct udp_hdr *)seg;
    size_t ulen = ntohs(h->len);
    if (ulen < sizeof *h || ulen > len)
        return 1;
    if (!h->sum || (iif != 1 && inet_checksum(seg, ulen, pseudo6_sum(src, dst, IPPROTO_UDP, (uint32_t)ulen)) != 0))
        return 1;                       /* (IPv6: a checksum always, RFC 8200; lo's: ours, unchecked as udp_rx's) */
    uint16_t sport = ntohs(h->sport), dport = ntohs(h->dport);
    if (in6_is_mc(dst)) {               /* to every socket on the port that joined the group */
        for (struct socket *s = sockets; s; s = s->next)
            if (s->domain == AF_INET && s->type == SOCK_DGRAM && s->proto == IPPROTO_UDP && s->lport == dport &&
                s->net == net_now() && takes6(s) && (!s->in6 || in6_is_any(s->lip6) || in6_eq(s->lip6, dst)) &&
                joined(s, dst, iif) && if_ok(s))
                deliver6(s, src, sport, iif, seg + sizeof *h, ulen - sizeof *h);
        return 1;
    }
    struct socket *best = 0;
    int best_score = -1;
    uint32_t same = 0;
    for (struct socket *s = sockets; s; s = s->next) {
        if (s->domain != AF_INET || s->type != SOCK_DGRAM || s->proto != IPPROTO_UDP ||
            s->lport != dport || s->net != net_now() || !takes6(s))
            continue;
        if (s->in6 && !in6_is_any(s->lip6) && !in6_eq(s->lip6, dst))
            continue;
        if ((s->connected && (!in6_eq(s->rip6, src) || s->rport != sport)) || !if_ok(s))
            continue;
        int score = (s->connected ? 4 : 0) + (!in6_is_any(s->lip6) ? 2 : 0) + (s->o.bindif ? 1 : 0);
        if (score > best_score) {
            best = s;
            best_score = score;
            same = 1;
        } else if (score == best_score && sock_shares(s, best) &&
                   next_takes((uint32_t)src[12] << 24 | (uint32_t)src[13] << 16 | (uint32_t)src[14] << 8 | src[15],
                              sport, ++same)) {
            best = s;
        }
    }
    if (best)
        deliver6(best, src, sport, iif, seg + sizeof *h, ulen - sizeof *h);
    return best != 0;
}

static long udp6_send(struct socket *s, const uint8_t *dst, uint32_t scope, uint16_t dport, const char *buf,
                      uint64_t n)
{
    if (n > 65535 - sizeof(struct udp_hdr))
        return -EMSGSIZE;
    if (!dport)
        return -EINVAL;
    uint8_t src[16];
    scope = scope ? scope : (uint32_t)tx_if6(s, dst);
    long bad = src6_for(s, dst, scope, src);
    if (bad < 0)
        return bad;
    if (autoport(s) < 0)
        return -EAGAIN;
    uint8_t small[ETH_MTU], *own = 0;   /* (behind room for the IPv6 header: ip6_send_in) */
    if (n + sizeof(struct udp_hdr) > NET_DGRAM)
        return -EMSGSIZE;
    if (n + sizeof(struct udp_hdr) + 40 > ETH_MTU && !(own = kmalloc(n + sizeof(struct udp_hdr) + 40)))
        return -ENOBUFS;
    uint8_t *seg = (own ? own : small) + 40;
    struct udp_hdr *h = (struct udp_hdr *)seg;
    h->sport = htons(s->lport);
    h->dport = htons(dport);
    h->len = htons((uint16_t)(sizeof *h + n));
    h->sum = 0;
    memcpy(seg + sizeof *h, buf, n);
    uint16_t sum = inet_checksum(seg, sizeof *h + n, pseudo6_sum(src, dst, IPPROTO_UDP, (uint32_t)(sizeof *h + n)));
    h->sum = sum ? sum : 0xFFFF;
    tx_begin(s, 1);
    net_mc_noloop = s->o.mcnoloop6;
    int mc = in6_is_mc(dst);            /* (multicast: IPV6_MULTICAST_IF's interface, hop limit 1 by default) */
    uint8_t *was = own_begin(own);
    int sent = ip6_send_in(src, dst, (int)scope, IPPROTO_UDP, mc ? (s->mchops6 ? s->mchops6 : 1) : s->hlim6, seg,
                           sizeof *h + n);
    own_end(own, was);
    tx_end();
    if (sent == IP_FILTERED)
        return -EPERM;
    return sent < 0 ? sent : (long)n;
}

/* ICMPv6: ping sockets (SOCK_DGRAM: echo requests out, the kernel's
   identifier, its replies back) and raw ones (SOCK_RAW: any message out,
   the checksum the kernel's as Linux's; every message in, as ICMP6_FILTER
   lets it, without the IPv6 header) */
static long icmp6_send(struct socket *s, const uint8_t *dst, uint32_t scope, const char *buf, uint64_t n)
{
    if (n < 4 || n > 65535)
        return -EINVAL;
    if (s->type == SOCK_DGRAM && (n < 8 || (uint8_t)buf[0] != 128 || buf[1] != 0))
        return -EINVAL;
    uint8_t src[16];
    scope = scope ? scope : (uint32_t)tx_if6(s, dst);
    long bad = src6_for(s, dst, scope, src);
    if (bad < 0)
        return bad;
    static uint8_t msg[NET_DGRAM];
    if (n > sizeof msg)
        return -EMSGSIZE;
    memcpy(msg, buf, n);
    if (s->type == SOCK_DGRAM) {
        if (autoport(s) < 0)
            return -EAGAIN;
        msg[4] = (uint8_t)(s->lport >> 8);
        msg[5] = (uint8_t)s->lport;
    }
    msg[2] = msg[3] = 0;
    uint16_t sum = inet_checksum(msg, n, pseudo6_sum(src, dst, IPPROTO_ICMPV6, (uint32_t)n));
    memcpy(msg + 2, &sum, 2);
    tx_begin(s, 1);
    int sent = ip6_send(src, dst, (int)scope, IPPROTO_ICMPV6, s->hlim6, msg, n);
    tx_end();
    if (sent == IP_FILTERED)
        return -EPERM;
    return sent < 0 ? sent : (long)n;
}

/* raw IPv6 sockets of other protocols: the upper layer's bytes in (no
   IPv6 header, as Linux's), out with the kernel's header; IPV6_CHECKSUM:
   a checksum at that offset, made going out, checked coming in */
int raw6_rx(const uint8_t *pkt, size_t len, uint8_t nh, const uint8_t *l4, size_t l4len)
{
    (void)len;
    int n = 0;
    for (struct socket *s = sockets; s; s = s->next) {
        if (s->domain != AF_INET || !s->v6 || s->type != SOCK_RAW || s->proto != nh || nh == IPPROTO_ICMPV6 ||
            s->net != net_now())
            continue;
        if ((s->in6 && !in6_is_any(s->lip6) && !in6_eq(s->lip6, pkt + 24)) || !if_ok(s))
            continue;
        if (s->csum6 >= 0 && ((size_t)s->csum6 + 2 > l4len ||
                              inet_checksum(l4, l4len, pseudo6_sum(pkt + 8, pkt + 24, nh, (uint32_t)l4len)) != 0))
            continue;
        deliver6(s, pkt + 8, 0, 0, l4, l4len);
        n++;
    }
    return n;
}

static long raw6_send(struct socket *s, const uint8_t *dst, uint32_t scope, const char *buf, uint64_t n)
{
    if (n > 65535)
        return -EMSGSIZE;
    uint8_t src[16];
    scope = scope ? scope : (uint32_t)tx_if6(s, dst);
    long bad = src6_for(s, dst, scope, src);
    if (bad < 0)
        return bad;
    static uint8_t m[NET_DGRAM];
    if (n > sizeof m)
        return -EMSGSIZE;
    memcpy(m, buf, n);
    if (s->csum6 >= 0) {
        if ((uint64_t)s->csum6 + 2 > n)
            return -EINVAL;
        m[s->csum6] = m[s->csum6 + 1] = 0;
        uint16_t c = inet_checksum(m, n, pseudo6_sum(src, dst, (uint8_t)s->proto, (uint32_t)n));
        memcpy(m + s->csum6, &c, 2);
    }
    tx_begin(s, 1);
    int sent = ip6_send(src, dst, in6_is_mc(dst) && !scope ? s->mcif6 : (int)scope, (uint8_t)s->proto, s->hlim6, m, n);
    tx_end();
    if (sent == IP_FILTERED)
        return -EPERM;
    return sent < 0 ? sent : (long)n;
}

void icmp6_raw_rx(const uint8_t *pkt, const uint8_t *m, size_t len)
{
    const uint8_t *src = pkt + 8, *dst = pkt + 24;
    for (struct socket *s = sockets; s; s = s->next) {
        if (s->domain != AF_INET || !s->v6 || s->proto != IPPROTO_ICMPV6 || s->net != net_now())
            continue;
        if ((s->in6 && !in6_is_any(s->lip6) && !in6_eq(s->lip6, dst)) || !if_ok(s))
            continue;
        if (s->type == SOCK_DGRAM) {
            if (len < 8 || m[0] != 129 || (uint16_t)(m[4] << 8 | m[5]) != s->lport)
                continue;
        } else if (s->icmp6_filter[m[0] >> 5] & (1u << (m[0] & 31))) {
            continue;                   /* (ICMP6_FILTER: a set bit blocks the type) */
        }
        deliver6(s, src, 0, 0, m, len);
    }
}

/* ---- ICMP errors (ticket 0093), as Linux: the errno each unreachable code means, and whether it is hard
   (a connected socket fails by it even without IP_RECVERR; a connecting TCP one at once) ---- */
static const struct { uint8_t err, fatal; } unreach[16] = {
    { ENETUNREACH, 0 }, { EHOSTUNREACH, 0 }, { ENOPROTOOPT, 1 }, { ECONNREFUSED, 1 }, { EMSGSIZE, 0 },
    { EOPNOTSUPP, 0 }, { ENETUNREACH, 1 }, { EHOSTDOWN, 1 }, { ENONET, 1 }, { ENETUNREACH, 1 },
    { EHOSTUNREACH, 1 }, { ENETUNREACH, 0 }, { EHOSTUNREACH, 0 }, { EHOSTUNREACH, 1 }, { EHOSTUNREACH, 1 },
    { EHOSTUNREACH, 1 },
};

/* neither error option set any more: what is queued goes */
static void errq_off(struct socket *s)
{
    if (s->recverr || s->recverr6)
        return;
    while (s->eq_head) {
        struct errq *e = s->eq_head;
        s->eq_head = e->next;
        kfree(e);
    }
    s->eq_tail = 0, s->eq_count = 0;
}

/* the socket told: its error queue (IP_RECVERR), its pending error (IP_RECVERR, or a hard one when connected) */
static void err_to_socket(struct socket *s, int err, int fatal, uint32_t from, const uint8_t *msg, uint32_t dst,
                          uint16_t dport, const uint8_t *payload, size_t plen, const uint8_t *from6)
{
    int wants = from6 ? s->recverr6 : s->recverr;
    if (wants && s->eq_count < 16) {
        struct errq *e = kmalloc(sizeof *e + plen);
        if (e) {
            memset(e, 0, sizeof *e);
            e->ee_errno = (uint32_t)err;
            e->origin = 2;              /* SO_EE_ORIGIN_ICMP */
            e->type = msg[0], e->code = msg[1];
            e->info = msg[0] == 3 && msg[1] == 4 ? (uint32_t)(msg[6] << 8 | msg[7]) : 0;   /* (frag needed: the MTU) */
            e->offender = from, e->dst = dst, e->dport = dport;
            if (from6) {                /* (ICMPv6: msg quotes the packet's IPv6 header, its destination there) */
                e->is6 = 1;
                e->origin = 3;          /* SO_EE_ORIGIN_ICMP6 */
                memcpy(e->offender6, from6, 16);
                memcpy(e->dst6, msg + 8 + 24, 16);
                e->info = msg[0] == 2 ? (uint32_t)msg[4] << 24 | (uint32_t)msg[5] << 16 | (uint32_t)msg[6] << 8 | msg[7] : 0;
            }
            e->len = (uint16_t)plen;
            memcpy(e->data, payload, plen);
            if (s->eq_tail)
                s->eq_tail->next = e;
            else
                s->eq_head = e;
            s->eq_tail = e;
            s->eq_count++;
        }
    }
    if (wants || (fatal && s->connected))
        s->err = err;
    wakeup(s);
    sock_poll_wake(s);
}

/* an ICMPv6 error (unreachable, packet too big, time exceeded, parameter
   problem) quoting one of our IPv6 packets: its socket told, as Linux's
   icmpv6_err_convert says */
void ip6_err_rx(const uint8_t *from, const uint8_t *msg, size_t len)
{
    if (len < 8 + 40 + 8)
        return;
    const uint8_t *ip = msg + 8;
    if ((ip[0] >> 4) != 6)
        return;
    static const uint8_t un[7] = { ENETUNREACH, EACCES, EHOSTUNREACH, EHOSTUNREACH, ECONNREFUSED, EACCES, EACCES };
    int err, fatal;
    if (msg[0] == 1)
        err = msg[1] < 7 ? un[msg[1]] : EHOSTUNREACH, fatal = 1;
    else if (msg[0] == 2)
        err = EMSGSIZE, fatal = 0;      /* (packet too big: the path's MTU kept, ip6_pmtu) */
    else if (msg[0] == 3)
        err = EHOSTUNREACH, fatal = 0;
    else if (msg[0] == 4)
        err = EPROTO, fatal = 1;
    else
        return;
    const uint8_t *isrc = ip + 8, *idst = ip + 24;
    uint32_t pmtu = (uint32_t)msg[4] << 24 | (uint32_t)msg[5] << 16 | (uint32_t)msg[6] << 8 | msg[7];
    if (msg[0] == 2)
        ip6_pmtu_set(idst, pmtu);
    uint8_t nh = ip[6];
    if (nh != IPPROTO_TCP && nh != IPPROTO_UDP && nh != IPPROTO_ICMPV6)
        return;                         /* (past extension headers: not looked into) */
    const uint8_t *l4 = ip + 40;
    uint16_t sport = (uint16_t)(l4[0] << 8 | l4[1]), dport = (uint16_t)(l4[2] << 8 | l4[3]);
    if (nh == IPPROTO_TCP) {
        tcp_icmp_err6(isrc, sport, idst, dport, err, fatal, pmtu);
        return;
    }
    if (nh == IPPROTO_ICMPV6) {         /* (ping: the echo request back) */
        for (struct socket *s = sockets; s && l4[0] == 128; s = s->next)
            if (s->domain == AF_INET && s->v6 && s->type == SOCK_DGRAM && s->proto == IPPROTO_ICMPV6 &&
                s->net == net_now() && s->lport == (uint16_t)(l4[4] << 8 | l4[5])) {
                err_to_socket(s, err, fatal, 0, msg, 0, 0, l4, len - 8 - 40, from);
                return;
            }
        return;
    }
    for (struct socket *s = sockets; s; s = s->next) {
        if (s->domain != AF_INET || s->type != SOCK_DGRAM || s->proto != IPPROTO_UDP || s->net != net_now() ||
            !takes6(s) || s->lport != sport)
            continue;
        if (s->in6 && !in6_is_any(s->lip6) && !in6_eq(s->lip6, isrc))
            continue;
        if (s->connected && (!in6_eq(s->rip6, idst) || s->rport != dport))
            continue;
        err_to_socket(s, err, fatal, 0, msg, 0, dport, l4 + 8, len - 8 - 40 - 8, from);
        return;
    }
}

void icmp_err_rx(uint32_t from, const uint8_t *msg, size_t len)
{
    if (len < 8 + 20 + 8)
        return;
    const uint8_t *ip = msg + 8;
    size_t hl = (size_t)(ip[0] & 15) * 4;
    if ((ip[0] >> 4) != 4 || hl < 20 || len < 8 + hl + 8)
        return;
    int err, fatal;
    if (msg[0] == 3)
        err = unreach[msg[1] & 15].err, fatal = msg[1] < 16 ? unreach[msg[1]].fatal : 1;
    else if (msg[0] == 11)
        err = EHOSTUNREACH, fatal = 0;  /* (time exceeded) */
    else if (msg[0] == 12)
        err = EPROTO, fatal = 1;        /* (parameter problem) */
    else
        return;
    uint32_t isrc = (uint32_t)ip[12] << 24 | (uint32_t)ip[13] << 16 | (uint32_t)ip[14] << 8 | ip[15];
    uint32_t idst = (uint32_t)ip[16] << 24 | (uint32_t)ip[17] << 16 | (uint32_t)ip[18] << 8 | ip[19];
    const uint8_t *l4 = ip + hl;
    size_t l4len = len - 8 - hl;
    if (ip[9] == IPPROTO_TCP) {
        tcp_icmp_err(isrc, (uint16_t)(l4[0] << 8 | l4[1]), idst, (uint16_t)(l4[2] << 8 | l4[3]), err, fatal);
        return;
    }
    for (struct socket *s = sockets; s; s = s->next) {
        if (s->domain != AF_INET || s->type != SOCK_DGRAM || s->net != net_now() || s->ghost || s->in6)
            continue;
        if (ip[9] == IPPROTO_UDP && s->proto == IPPROTO_UDP) {
            uint16_t sport = (uint16_t)(l4[0] << 8 | l4[1]), dport = (uint16_t)(l4[2] << 8 | l4[3]);
            if (s->lport != sport || (s->lip && s->lip != isrc) ||
                (s->connected && (s->rip != idst || s->rport != dport)))
                continue;
            err_to_socket(s, err, fatal, from, msg, idst, dport, l4 + 8, l4len - 8, 0);
            return;
        }
        if (ip[9] == IPPROTO_ICMP && s->proto == IPPROTO_ICMP && l4[0] == 8 &&
            s->lport == (uint16_t)(l4[4] << 8 | l4[5])) {
            err_to_socket(s, err, fatal, from, msg, idst, 0, l4, l4len, 0); /* (ping: the echo request back) */
            return;
        }
    }
}

/* around a send: the socket's mark and whether it may be fragmented
   (IP_PMTUDISC_DO/PROBE, IPV6_DONTFRAG: never; Linux's default WANT: yes) */
static void tx_begin(struct socket *s, int six)
{
    net_tx_opt.ttl = (uint8_t)(cm_tx.ttl ? cm_tx.ttl : six ? 0 : s->o.ttl);
    net_tx_opt.tos = (uint8_t)(cm_tx.tos >= 0 && cm_tx.on ? cm_tx.tos : six ? s->o.tclass6 : s->o.tos);
    net_tx_opt.oif = tx_if(s);
    net_tx_mark = s->mark;
    net_tx_cg = s->cg;
    net_fl = (struct net_flow){ .uid = s->uid, .proto = (uint8_t)s->proto, .tos = net_tx_opt.tos,
                                .sport = s->proto == IPPROTO_UDP ? s->lport : 0, .dport = s->proto == IPPROTO_UDP ? s->rport : 0 };
    uint32_t own = cm_tx.src ? cm_tx.src : s->lip;
    if (six)
        memcpy(net_fl.src, cm_tx.on && !in6_is_any(cm_tx.src6) ? cm_tx.src6 : s->lip6, 16);
    else
        net_fl.src[0] = (uint8_t)(own >> 24), net_fl.src[1] = (uint8_t)(own >> 16), net_fl.src[2] = (uint8_t)(own >> 8),
        net_fl.src[3] = (uint8_t)own;
    net_fl.nosrc = in6_is_any(net_fl.src);
    ip_dontfrag = s->pmtudisc4 == 2 || s->pmtudisc4 == 3;
    ip6_dontfrag = s->dontfrag6 || s->pmtudisc6 == 2 || s->pmtudisc6 == 3;
}

static void tx_end(void)
{
    net_tx_opt = (struct net_tx_opt){ 0 };
    net_mc_noloop = 0;
    net_fl = (struct net_flow){ 0 };
    net_tx_mark = 0;
    net_tx_cg = 0;
    ip_dontfrag = ip6_dontfrag = 0;
}

/* after tx_begin: to dst; a group's datagram has its own TTL and interface
   (IP_MULTICAST_TTL, _IF, or the bound address's). The source address */
static uint32_t tx_to(struct socket *s, uint32_t dst)
{
    uint32_t src = cm_tx.src ? cm_tx.src : (s->lip >> 28) == 14 ? 0 : s->lip;
    if ((dst >> 28) == 14) {
        net_tx_opt.ttl = (uint8_t)(cm_tx.ttl ? cm_tx.ttl : s->o.mcttl ? s->o.mcttl : 1);
        net_mc_noloop = s->o.mcnoloop;
        struct netdev *d = src ? net_addr_dev(src) : 0;
        if (!cm_tx.oif)
            net_tx_opt.oif = s->mcif4 ? s->mcif4 : s->o.bindif ? s->o.bindif : (src >> 24) == 127 ? 1 : d ? d->index : 0;
        if (!src && (d = netdev_by_index(net_tx_opt.oif)))
            src = d->ip;
        else if (!src && net_tx_opt.oif == 1)
            src = IP4(127, 0, 0, 1);
    } else if (!net_tx_opt.oif) {
        net_tx_opt.oif = s->o.ucif4;
    }
    return src ? src : net_src_for(dst);
}

uint32_t sock_tx_begin(struct socket *s, uint32_t dst)
{
    tx_begin(s, 0);
    return tx_to(s, dst);
}
void sock_tx_end(void) { tx_end(); }

static long udp_send(struct socket *s, uint32_t dst, uint16_t dport, const char *buf, uint64_t n)
{
    if (n > 65535 - 20 - sizeof(struct udp_hdr))
        return -EMSGSIZE;
    if (!s->broadcast && net_is_broadcast(dst))
        return -EACCES;                 /* (as Linux: SO_BROADCAST first, the second audit's low list) */
    if (autoport(s) < 0)
        return -EAGAIN;
    uint8_t small[ETH_MTU];             /* (behind room for the IP header: ip_send_in) */
    if (n + sizeof(struct udp_hdr) + 20 > NET_DGRAM)
        return -EMSGSIZE;
    uint8_t *own = 0;
    if (n + sizeof(struct udp_hdr) + 20 > ETH_MTU && !(own = kmalloc(n + sizeof(struct udp_hdr) + 20)))
        return -ENOBUFS;
    uint8_t *seg = (own ? own : small) + 20;
    struct udp_hdr *h = (struct udp_hdr *)seg;
    h->sport = htons(s->lport);
    h->dport = htons(dport);
    h->len = htons((uint16_t)(sizeof *h + n));
    h->sum = 0;
    memcpy(seg + sizeof *h, buf, n);
    tx_begin(s, 0);
    net_fl.dport = dport;
    uint32_t src = tx_to(s, dst);
    uint16_t sum = inet_checksum(seg, sizeof *h + n, pseudo_sum(src, dst, IPPROTO_UDP, (uint16_t)(sizeof *h + n)));
    h->sum = sum ? sum : 0xFFFF;
    uint8_t *was = own_begin(own);
    int sent = ip_send_in(src, dst, IPPROTO_UDP, seg, sizeof *h + n);
    own_end(own, was);
    tx_end();
    if (sent < 0)
        return sent == IP_FILTERED ? -EPERM : sent == -EMSGSIZE ? -EMSGSIZE : net_noroute();  /* (filtered: EPERM, as Linux) */
    return (long)n;
}

/* ICMP echo sockets: the program writes an echo request (type 8), the
   kernel stamps its identifier and checksum; replies with that identifier
   come back (SOCK_RAW: behind a 20-byte IP header, as Linux gives them). */
void icmp_rx_reply(uint32_t src, const uint8_t *msg, size_t len)
{
    uint16_t id = (uint16_t)(msg[4] << 8 | msg[5]);
    for (struct socket *s = sockets; s; s = s->next) {
        if (s->domain != AF_INET || s->proto != IPPROTO_ICMP || s->type != SOCK_DGRAM ||
            s->lport != id || s->net != net_now() || !if_ok(s))
            continue;
        if (cg_in(s->cg))
            udp_deliver(s, src, 0, msg, len);
    }
}

static long icmp_send(struct socket *s, uint32_t dst, const char *buf, uint64_t n)
{
    if (n < 8)
        return -EINVAL;
    if (n > 65535 - 20)
        return -EMSGSIZE;
    uint8_t small[ETH_MTU];
    static uint8_t large[NET_DGRAM];
    if (n > sizeof large)
        return -EMSGSIZE;
    uint8_t *msg = n <= ETH_MTU ? small : large;
    memcpy(msg, buf, n);
    /* a ping socket (no CAP_NET_RAW) sends echo requests and nothing
       else, as Linux (EINVAL); it sent any type before (the audit's low
       list) */
    if (s->type == SOCK_DGRAM && (msg[0] != 8 || msg[1] != 0))
        return -EINVAL;
    if (s->type == SOCK_DGRAM) {
        if (autoport(s) < 0)
            return -EAGAIN;
        msg[4] = (uint8_t)(s->lport >> 8);
        msg[5] = (uint8_t)s->lport;
    }
    msg[2] = msg[3] = 0;
    uint16_t sum = inet_checksum(msg, n, 0);
    memcpy(msg + 2, &sum, 2);
    tx_begin(s, 0);
    int sent = ip_send(tx_to(s, dst), dst, IPPROTO_ICMP, msg, n);
    tx_end();
    if (sent == IP_FILTERED)
        return -EPERM;
    if (sent < 0)
        return sent == -EMSGSIZE ? -EMSGSIZE : net_noroute();
    return (long)n;
}


/* peek: MSG_PEEK and/or MSG_TRUNC (then the whole length is returned) */
/* until a datagram waits: 0, or what ends the wait (0 with none: shut down) */
static long dgram_wait(struct socket *s, int nonblock)
{
    uint64_t until = 0;
    if (s->err && s->domain == AF_NETLINK) {    /* (lost messages told before those that are there) */
        int e = s->err;
        s->err = 0;
        return -e;
    }
    while (!s->rq_head) {
        if (s->err && s->domain != AF_PACKET) { /* (an ICMP error for it: once, as Linux's sock_error) */
            int e = s->err;
            s->err = 0;
            return -e;
        }
        if (s->shut_rd)                 /* (what comes after the shutdown is still read, as on Linux) */
            return 0;
        if (nonblock)
            return -EAGAIN;
        int w = sock_wait(s, s, &until, 0);
        if (w < 0)
            return w;
    }
    return 0;
}

/* the first datagram off the queue, the caller's now (recvfrom copies it
   to the user from there: no bounce buffer) */
static long dgram_take(struct socket *s, int nonblock, struct dgram **out)
{
    *out = 0;
    long w = dgram_wait(s, nonblock);
    if (w < 0 || !s->rq_head)
        return w;
    struct dgram *d = s->rq_head;
    s->rq_head = d->next;
    if (!s->rq_head)
        s->rq_tail = 0;
    rq_took(s, d);
    *out = d;
    return 0;
}

static long dgram_recv(struct socket *s, char *buf, uint64_t n, int nonblock, int peek,
                       struct dgram *from)
{
    long w = dgram_wait(s, nonblock);
    if (w < 0 || !s->rq_head)
        return w;
    struct dgram *d = s->rq_head;
    uint64_t k = n < d->len ? n : d->len;
    if (from)
        memcpy(from, d, sizeof *d);
    long r = (peek & MSG_TRUNC) ? (long)d->len : (long)k;
    /* the copy to the user may sleep, and another reader take d meanwhile:
       taken off first; a peek copies it (ticket 0023) */
    if (peek & 0x02) {                  /* MSG_PEEK */
        char *c = kmalloc(k ? k : 1);
        if (!c)
            return -ENOMEM;
        memcpy(c, d->data, k);
        memcpy(buf, c, k);
        kfree(c);
        return r;
    }
    s->rq_head = d->next;
    if (!s->rq_head)
        s->rq_tail = 0;
    rq_took(s, d);
    memcpy(buf, d->data, k);
    kfree(d);
    return r;
}

/* ---- read, write, poll ---- */

int sock_tcp(const struct socket *s)    /* (over IPv6 too: domain is AF_INET, v6 says the rest) */
{
    return s->type == SOCK_STREAM && s->domain == AF_INET;
}

long sock_read(struct socket *s, char *buf, uint64_t n, int nonblock)
{
    if (s->domain == AF_UNIX)
        return unix_recv(s, buf, n, nonblock, 0, 0);
    if (s->type == SOCK_STREAM)
        return tcp_recv(s, buf, n, nonblock, 0);
    return dgram_recv(s, buf, n, nonblock, 0, 0);
}

static long send_to(struct socket *s, const char *buf, uint64_t n, int nonblock,
                    int has_dst, uint32_t dst, uint16_t dport)
{
    if (s->type == SOCK_STREAM)
        return tcp_send(s, buf, n, nonblock);
    if (!has_dst) {
        if (!s->connected)
            return -EDESTADDRREQ;
        if (s->shut_wr)
            return -EPIPE;
        if (s->in6)
            return s->proto == IPPROTO_ICMPV6 ? icmp6_send(s, s->rip6, s->scope6, buf, n)
                   : s->type == SOCK_RAW      ? raw6_send(s, s->rip6, s->scope6, buf, n)
                                              : udp6_send(s, s->rip6, s->scope6, s->rport, buf, n);
        dst = s->rip;
        dport = s->rport;
    }
    if (s->shut_wr)
        return -EPIPE;                  /* (no SIGPIPE, as Linux's datagrams) */
    if (s->proto == IPPROTO_ICMPV6)
        return -EAFNOSUPPORT;           /* (to an IPv4 address) */
    if (s->proto == IPPROTO_ICMP && !s->hdrincl)
        return icmp_send(s, dst, buf, n);
    if (s->type == SOCK_RAW)
        return raw_send(s, dst, buf, n);
    return udp_send(s, dst, dport, buf, n);
}

long sock_write(struct socket *s, const char *buf, uint64_t n, int nonblock)
{
    if (s->domain == AF_UNIX)
        return unix_send(s, buf, n, nonblock, 0, 0);
    if (s->domain == AF_NETLINK)
        return nl_send(s, buf, n);
    if (s->domain == AF_PACKET)
        return packet_send(s, buf, n, 0, 0);
    return send_to(s, buf, n, nonblock, 0, 0, 0);
}

/* Pollers all sleep on poll_chan: a socket wakes them only if one looked
   at it since it last did (as a pipe: fs/pipe.c). A unix socket's poll
   also marks its peer (a writer's room is in the peer's ring), a TCP
   socket's state is woken through its own socket or its listener. */
void sock_poll_wake(struct socket *s)
{
    if (s && s->async && s->owner) {    /* O_ASYNC: SIGIO to the owner at each change, as Linux's */
        struct proc *p = s->owner > 0 ? proc_find(s->owner) : 0;
        int sig = s->sigio ? s->sigio : SIGIO;
        if (p)
            signal_send_process(p, sig);
        else if (s->owner < 0)
            signal_send_group(-s->owner, sig);
    }
    if (s && s->polled) {
        s->polled = 0;
        poll_wake_key(s);               /* (its own pollers: every idle daemon woke at each packet, looked and slept) */
    }
}

int sock_poll(struct socket *s)
{
    s->polled = 1;
    poll_key(s);
    if (s->domain == AF_UNIX)
        return unix_poll(s);
    if (s->type == SOCK_STREAM)
        return tcp_poll(s);
    return (s->rq_head || (s->domain == AF_PACKET && packet_ring_poll(s)) ? POLLIN : 0) | POLLOUT | (s->err || s->eq_head ? POLLERR : 0) |
           (s->shut_rd ? POLLIN | SK_RDHUP : 0) | (s->shut_rd && s->shut_wr ? POLLHUP : 0);
}

/* ---- /proc/net/tcp and /proc/net/udp ---- */

/* addresses as Linux prints them: the network-order word as %08X */
/* an IPv6 address as /proc/net/tcp6 prints it: each 32-bit word as %08X (its bytes as the host holds them) */
static int hex6(char *out, size_t n, const uint8_t *a)
{
    int k = 0;
    for (int i = 0; i < 16; i += 4) {
        uint32_t w;
        memcpy(&w, a + i, 4);
        k += ksnprintf(out + k, n - (size_t)k, "%08X", w);
    }
    return k;
}

/* an AF_INET6 socket's IPv4 endpoint as ::ffff:a.b.c.d (0: ::) */
static void mapped(uint8_t *a, uint32_t ip)
{
    memset(a, 0, 16);
    if (!ip)
        return;
    a[10] = a[11] = 0xFF;
    a[12] = (uint8_t)(ip >> 24), a[13] = (uint8_t)(ip >> 16), a[14] = (uint8_t)(ip >> 8), a[15] = (uint8_t)ip;
}

/* a line of them */
struct row {
    uint8_t l6[16], r6[16];             /* (tcp6, udp6) */
    uint32_t lip, rip;
    uint16_t lport, rport;
    int st;
    uint32_t tx, rx, uid;
    uint64_t ino;
};

static long row_put(char *buf, size_t n, int sl, int six, const struct row *r)
{
    char la[40], ra[40];
    if (six) {
        hex6(la, sizeof la, r->l6);
        hex6(ra, sizeof ra, r->r6);
    } else {
        ksnprintf(la, sizeof la, "%08X", htonl(r->lip));
        ksnprintf(ra, sizeof ra, "%08X", htonl(r->rip));
    }
    return ksnprintf(buf, n, "%4d: %s:%04X %s:%04X %02X %08X:%08X 00:00000000 00000000 %5u        0 %llu 1 0000000000000000\n",
                     sl, la, r->lport, ra, r->rport, r->st, r->tx, r->rx, r->uid, r->ino);
}

/* a connection's part of it: 0, not one Linux lists (over) */
static int row_tcb(struct row *r, struct tcb *t)
{
    r->st = tcp_state_code(t);
    if (r->st == 7)
        return 0;
    tcp_endpoints(t, &r->lip, &r->lport, &r->rip, &r->rport);
    if (!tcp_endpoints6(t, r->l6, r->r6))
        mapped(r->l6, r->lip), mapped(r->r6, r->rip);
    tcp_proc_queues(t, &r->tx, &r->rx);
    if (r->st == 6)
        r->uid = 0, r->ino = 0;         /* (TIME_WAIT: no socket's any more) */
    return 1;
}

/* proto | 0x100: /proc/net/tcp6, udp6 (the AF_INET6 sockets; the others: AF_INET's) */
long net_proc_sockets(char *buf, size_t n, int proto)
{
    int six = proto >> 8;
    proto &= 0xFF;
    long len = ksnprintf(buf, n, six ? "  sl  local_address                         remote_address                        st "
                                       "tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n"
                                     : "  sl  local_address rem_address   st tx_queue rx_queue tr "
                                       "tm->when retrnsmt   uid  timeout inode\n");
    int sl = 0;
    for (struct socket *s = sockets; s && len < (long)n; s = s->next) {
        if (s->domain != AF_INET || s->proto != proto || s->net != net_now() || (s->v6 != 0) != six)
            continue;                   /* (the reader's namespace's: the second audit) */
        struct row r;
        memset(&r, 0, sizeof r);
        r.lip = s->lip;
        r.lport = s->lport;
        r.uid = s->uid;
        r.ino = s->id;
        if (s->in6 || s->ghost)
            memcpy(r.l6, s->lip6, 16);
        else
            mapped(r.l6, s->lip);
        if (proto == IPPROTO_TCP) {
            if (s->listening) {
                r.st = 10;
                r.rx = (uint32_t)s->nq;
            } else if (!s->tcb || !row_tcb(&r, s->tcb)) {
                continue;               /* (not bound to anything yet, or over) */
            }
        } else {
            if (!s->lport)
                continue;
            r.st = s->connected ? 1 : 7;
            r.rx = (uint32_t)s->rq_count;
            if (s->connected) {
                r.rip = s->rip;
                r.rport = s->rport;
                if (s->in6)
                    memcpy(r.r6, s->rip6, 16);
                else
                    mapped(r.r6, s->rip);
            }
        }
        len += row_put(buf + len, n - (size_t)len, sl++, six, &r);
    }
    /* the connections no program has: closed and finishing, or not accepted yet (inode 0, as Linux) */
    for (struct tcb *t = proto == IPPROTO_TCP ? tcp_unowned(0, net_now(), six) : 0; t && len < (long)n;
         t = tcp_unowned(t, net_now(), six)) {
        struct row r;
        memset(&r, 0, sizeof r);
        r.uid = tcp_uid(t);
        if (row_tcb(&r, t))
            len += row_put(buf + len, n - (size_t)len, sl++, six, &r);
    }
    return len < (long)n ? len : (long)n;
}

/* ---- syscalls ---- */

static struct socket *fd_sock(long fd, int *err)
{
    *err = 0;
    struct file *f = fd_get(fd);
    if (!f) {
        *err = -EBADF;
        return 0;
    }
    if (f->kind != FILE_SOCKET) {
        *err = -ENOTSOCK;
        return 0;
    }
    if (current && f->sock)
        current->net_use = f->sock->net;    /* (cleared when the syscall ends) */
    return f->sock;
}

static int nonblocking(long fd)
{
    struct file *f = fd_get(fd);
    return f && (f->flags & 04000);
}

static long install_socket(struct socket *s, int flags)
{
    struct file *f = kzalloc(sizeof *f);
    if (!f) {
        sock_close(s);
        return -ENOMEM;
    }
    f->kind = FILE_SOCKET;
    f->refs = 1;
    f->flags = 2 | (flags & SOCK_NONBLOCK);      /* O_RDWR */
    f->sock = s;
    int fd = fd_install(f, 0, flags & SOCK_CLOEXEC);
    if (fd < 0)
        file_close(f);
    return fd;
}

/* a netlink port id another socket holds (its protocol's, in its
   namespace: ids are unique there, as Linux's netlink_insert keeps them;
   the unicast of uevent_send finds its socket by it) */
static int nl_taken(const struct socket *s, int proto, struct ns *net, uint32_t port)
{
    for (struct socket *o = sockets; o; o = o->next)
        if (o != s && o->domain == AF_NETLINK && o->lip == port && (!net || (o->proto == proto && o->net == net)))
            return 1;
    return 0;
}

/* netlink sockets' port ids: the process id for its first, then unique
   (any protocol's: one a socket bound by hand included) */
static uint32_t nl_port(void)
{
    static uint32_t next = 0x80000000u;
    uint32_t want = (uint32_t)current->tgid;
    while (nl_taken(0, 0, 0, want))
        want = next++ | 0x80000000u;
    return want;
}

/* struct sockaddr_nl: family, pad, port id, groups */
static int put_nl_addr(unsigned long addr, unsigned long lenp, uint32_t port)
{
    uint32_t sa[3] = { NL_FAMILY, port, 0 };
    uint32_t len;
    if (get_user(len, lenp))
        return -EFAULT;
    if (copy_to_user(addr, sa, len < 12 ? len : 12))
        return -EFAULT;
    len = 12;
    return put_user(len, lenp);
}

/* net.ipv4.ping_group_range: the groups that may open ping sockets (both
   ends taken). Everyone by default (Linux's "1 0" lets nobody: ping would
   need CAP_NET_RAW, which busybox's does not have) */
int ping_group_ok(void)
{
    struct proc *p = current;
    uint32_t lo = net_nif()->ping_group_lo, hi = net_nif()->ping_group_hi;
    if (p->egid >= lo && p->egid <= hi)
        return 1;
    for (int i = 0; i < p->ngroups; i++)
        if (p->groups[i] >= lo && p->groups[i] <= hi)
            return 1;
    return 0;
}

/* socket's and socketpair's: bits of type that say nothing, or a type past Linux's SOCK_MAX */
static int bad_type(int type)
{
    return (type & ~(0xF | SOCK_NONBLOCK | SOCK_CLOEXEC)) || (type & 0xF) > 10;
}

/* a UNIX socket's: 0 or the errno; SOCK_RAW means SOCK_DGRAM, as on Linux */
static int unix_args(int *type, int proto)
{
    if (proto && proto != AF_UNIX)
        return -EPROTONOSUPPORT;
    if (*type == SOCK_RAW)
        *type = SOCK_DGRAM;
    return *type == SOCK_STREAM || *type == SOCK_DGRAM || *type == SOCK_SEQPACKET ? 0 : -ESOCKTNOSUPPORT;
}

long sys_socket(int domain, int type, int proto)
{
    int flags = type & (SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (bad_type(type))
        return domain < 0 || domain > 45 ? -EAFNOSUPPORT : -EINVAL;
    type &= 0xF;
    if (domain == AF_UNIX) {
        int e = unix_args(&type, proto);
        if (e)
            return e;
        struct socket *s = unix_new(type);
        if (!s)
            return -ENOMEM;
        return install_socket(s, flags);
    }
    if (domain == AF_NETLINK) {
        if (type != SOCK_RAW && type != SOCK_DGRAM)
            return -ESOCKTNOSUPPORT;
        if (proto != 0 && proto != NETLINK_USERSOCK && proto != NETLINK_KOBJECT_UEVENT && proto != NETLINK_GENERIC &&
            proto != NETLINK_NETFILTER && proto != 4 /* NETLINK_SOCK_DIAG: unix_diag */)   /* NETLINK_ROUTE; hotplug events; generic (its controller); nftables (netlink.c) */
            return -EPROTONOSUPPORT;
        struct socket *s = sock_new(type, proto);
        if (!s)
            return -ENOMEM;
        s->domain = AF_NETLINK;
        s->lip = nl_port();
        return install_socket(s, flags);
    }
    if (domain == AF_PACKET) {
        int err;
        struct socket *s = packet_socket(type, proto, &err);
        return s ? install_socket(s, flags) : err;
    }
    /* AF_INET6: IPv4's sockets, named as IPv6 (Linux's dual stack with no
       IPv6 address: :: takes IPv4 as ::ffff:a.b.c.d; an IPv6 address is
       none of ours, or unreachable; IPV6_V6ONLY's binds, never hears) */
    int v6 = domain == 10;
    if (v6 && type == SOCK_RAW && (proto == 255 || proto == IPPROTO_TCP))
        return -EPROTONOSUPPORT;        /* (IPPROTO_RAW's header-included sends; raw TCP: not here) */
    if (v6 && proto == IPPROTO_ICMP)
        return -EPROTONOSUPPORT;
    if (!v6 && proto == IPPROTO_ICMPV6)
        return -EPROTONOSUPPORT;
    if (domain != AF_INET && !v6)
        return -EAFNOSUPPORT;
    if (type == SOCK_STREAM) {
        if (proto && proto != IPPROTO_TCP)
            return -EPROTONOSUPPORT;
        proto = IPPROTO_TCP;
    } else if (type == SOCK_DGRAM) {
        if (proto == 0)
            proto = IPPROTO_UDP;
        if (proto != IPPROTO_UDP && proto != IPPROTO_ICMP && proto != IPPROTO_ICMPV6)
            return -EPROTONOSUPPORT;
        if (proto != IPPROTO_UDP && !ping_group_ok())
            return -EACCES;             /* (a ping socket: net.ipv4.ping_group_range's groups, as Linux) */
    } else if (type == SOCK_RAW) {
        if (proto <= 0 || proto > 255)
            return -EPROTONOSUPPORT;
        if (!capable(CAP_NET_RAW))
            return -EPERM;              /* CAP_NET_RAW */
    } else {
        return -ESOCKTNOSUPPORT;
    }
    struct socket *s = sock_new(type, proto);
    if (!s)
        return -ENOMEM;
    s->v6 = (uint8_t)v6;
    s->csum6 = v6 && type == SOCK_RAW && proto == IPPROTO_ICMPV6 ? 2 : -1;     /* (ICMPv6's: always, as Linux) */
    return install_socket(s, flags);
}

long sys_socketpair(int domain, int type, int proto, unsigned long sv)
{
    int flags = type & (SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (domain != AF_UNIX) {            /* no pairs; but what is wrong with the arguments first, as Linux */
        long one = sys_socket(domain, type, proto);
        if (one < 0)
            return one;
        struct file *f = fd_get(one);
        fdtab_clear(current->fdt, (int)one);
        file_close(f);
        return -EOPNOTSUPP;
    }
    if (bad_type(type))
        return -EINVAL;
    type &= 0xF;
    int e = unix_args(&type, proto);
    if (e)
        return e;
    /* (looked at first: a bad sv is EFAULT with no descriptors made) */
    if (!uvm_range_ok(current, sv, 8))
        return -EFAULT;
    struct socket *a, *b;
    long r = unix_socketpair(type, &a, &b);
    if (r < 0)
        return r;
    long fa = install_socket(a, flags);
    if (fa < 0) {
        unix_close(b);
        return fa;
    }
    long fb = install_socket(b, flags);
    if (fb < 0) {
        struct file *f = fd_get(fa);
        fdtab_clear(current->fdt, (int)fa);
        file_close(f);
        return fb;
    }
    int32_t fds[2] = { (int32_t)fa, (int32_t)fb };
    if (copy_to_user(sv, fds, sizeof fds)) {
        for (int i = 0; i < 2; i++) {   /* (unmapped meanwhile: as if never made) */
            struct file *f = fd_get(fds[i]);
            if (f && f->kind == FILE_SOCKET && (f->sock == a || f->sock == b)) {
                fdtab_clear(current->fdt, fds[i]);
                file_close(f);
            }
        }
        return -EFAULT;
    }
    return 0;
}

/* an address from user space. An AF_INET6 socket's: :: (0), ::ffff:a.b.c.d
   (that), else GA_V6 (an IPv6 address: none here) or GA_V6ONLY (:: on an
   IPV6_V6ONLY socket: no IPv4) for the caller to answer */
#define GA_V6     1
#define GA_V6ONLY 2
struct sa6 {
    uint8_t a[16];
    uint32_t scope;
};
static struct sa6 ga6;                  /* get_addr's IPv6 address (GA_V6), read at once by its caller */
static int ga_any6;                     /* its address of no host (ip 0) was written as IPv6's, :: */
static int get_addr(struct socket *s, unsigned long addr, uint64_t len, uint32_t *ip, uint16_t *port)
{
    if (s->v6) {
        uint8_t a6[28];                 /* family, port, flowinfo, address, scope id */
        if (len < 2 || copy_from_user(a6, addr, 2))
            return len < 2 ? -EINVAL : -EFAULT;
        if (a6[CPU_BIG_ENDIAN] == 10 && !a6[!CPU_BIG_ENDIAN]) {
            if (len < 24)
                return -EINVAL;
            memset(a6 + 24, 0, 4);      /* (24 bytes: no scope id, as Linux's old form) */
            if (copy_from_user(a6, addr, len < 28 ? 24 : 28))
                return -EFAULT;         /* (all of it before ga6 is written: no fault, no sleep after) */
            *port = (uint16_t)(a6[2] << 8 | a6[3]);
            const uint8_t *x = a6 + 8;
            int zero10 = 1;
            for (int i = 0; i < 10; i++)
                zero10 &= x[i] == 0;
            uint32_t low = (uint32_t)x[12] << 24 | (uint32_t)x[13] << 16 | (uint32_t)x[14] << 8 | x[15];
            if (zero10 && !x[10] && !x[11] && !low) {
                *ip = 0;
                ga_any6 = 1;
                return s->v6only ? GA_V6ONLY : 0;
            }
            if (zero10 && x[10] == 0xff && x[11] == 0xff && !s->v6only) {
                *ip = low;
                ga_any6 = 0;
                return 0;
            }
            memcpy(ga6.a, x, 16);
            memcpy(&ga6.scope, a6 + 24, 4);     /* sin6_scope_id */
            return GA_V6;
        }
        if (s->v6only)
            return -EAFNOSUPPORT;
    }
    struct sockaddr_in_k sa;            /* (family, port, address: its first 8 bytes) */
    if (len < sizeof sa - 8)
        return -EINVAL;
    if (copy_from_user(&sa, addr, sizeof sa - 8))
        return -EFAULT;
    if (sa.family != AF_INET)
        return -EAFNOSUPPORT;
    *ip = ntohl(sa.addr);
    *port = ntohs(sa.port);
    ga_any6 = 0;
    return 0;
}

/* the address to send or connect to: get_addr's, and no host's (0.0.0.0, ::)
   is ourselves, as Linux: the address the socket is bound to, else
   127.0.0.1; ::1 for ::, but of a socket bound to an IPv4 address */
static int get_dest(struct socket *s, unsigned long addr, uint64_t len, uint32_t *ip, uint16_t *port)
{
    int r = get_addr(s, addr, len, ip, port);
    if (r == GA_V6ONLY || (r == 0 && !*ip && ga_any6 && !(s->lip && !s->in6))) {
        memset(&ga6, 0, sizeof ga6);
        ga6.a[15] = 1;
        return GA_V6;
    }
    if (r == 0 && !*ip)
        *ip = !s->v6 && s->lip && (s->lip >> 28) != 14 ? s->lip : IP4(127, 0, 0, 1);
    return r;
}

/* an AF_INET6 socket's name for ip: sockaddr_in6, ::ffff:a.b.c.d (:: for 0) */
static uint32_t name6(uint8_t *a6, uint32_t ip, uint16_t port)
{
    memset(a6, 0, 28);
    a6[CPU_BIG_ENDIAN] = 10;
    a6[2] = (uint8_t)(port >> 8);
    a6[3] = (uint8_t)port;
    if (ip) {
        a6[18] = a6[19] = 0xff;
        a6[20] = (uint8_t)(ip >> 24); a6[21] = (uint8_t)(ip >> 16);
        a6[22] = (uint8_t)(ip >> 8); a6[23] = (uint8_t)ip;
    }
    return 28;
}

static int put_addr6(unsigned long addr, unsigned long lenp, const uint8_t *a, uint16_t port, uint32_t scope)
{
    if (!addr)
        return 0;
    uint32_t len;
    if (get_user(len, lenp))
        return -EFAULT;
    uint8_t a6[28];
    memset(a6, 0, sizeof a6);
    a6[CPU_BIG_ENDIAN] = 10;
    a6[2] = (uint8_t)(port >> 8);
    a6[3] = (uint8_t)port;
    memcpy(a6 + 8, a, 16);
    if (in6_is_ll(a))
        memcpy(a6 + 24, &scope, 4);
    if (copy_to_user(addr, a6, len < 28 ? len : 28))
        return -EFAULT;
    len = 28;
    return put_user(len, lenp);
}

static int put_addr(struct socket *s, unsigned long addr, unsigned long lenp, uint32_t ip, uint16_t port)
{
    if (!addr)
        return 0;
    uint32_t len;
    if (get_user(len, lenp))
        return -EFAULT;
    if (s->v6) {
        uint8_t a6[28];
        uint32_t full = name6(a6, ip, port);
        if (copy_to_user(addr, a6, len < full ? len : full))
            return -EFAULT;
        return put_user(full, lenp);
    }
    struct sockaddr_in_k sa;
    memset(&sa, 0, sizeof sa);
    sa.family = AF_INET;
    sa.port = htons(port);
    sa.addr = htonl(ip);
    if (copy_to_user(addr, &sa, len < sizeof sa ? len : (uint32_t)sizeof sa))
        return -EFAULT;
    len = sizeof sa;
    return put_user(len, lenp);
}

long sys_bind(long fd, unsigned long addr, uint64_t len)
{
    int err;
    struct socket *s = fd_sock(fd, &err);
    if (!s)
        return err;
    if (s->domain == AF_UNIX)
        return unix_bind(s, addr, len);
    if (s->domain == AF_NETLINK) {
        uint32_t sa[3];                 /* family, port id, groups */
        if (len < 12)
            return -EINVAL;
        if (copy_from_user(sa, addr, sizeof sa))
            return -EFAULT;
        if (sa[1] && sa[1] != s->lip) {
            if (nl_taken(s, s->proto, s->net, sa[1]))
                return -EADDRINUSE;     /* (another socket's: never two with one id) */
            s->lip = sa[1];
        }
        /* groups: the hotplug events (1: the kernel's, 2: udevd's); route's
           (links, addresses, routes changed) */
        if (s->proto == NETLINK_USERSOCK && sa[2] && !capable(CAP_NET_ADMIN))
            return -EPERM;              /* (its groups: CAP_NET_ADMIN's, as Linux) */
        s->nl_groups = s->proto == NETLINK_KOBJECT_UEVENT || s->proto == NETLINK_ROUTE ||
                       s->proto == NETLINK_USERSOCK ? sa[2] : 0;
        return 0;
    }
    if (s->domain == AF_PACKET)
        return packet_bind(s, addr, len);
    uint32_t ip;
    uint16_t port;
    int r = get_addr(s, addr, len, &ip, &port);
    if (r < 0)
        return r;
    if (r == GA_V6 || r == GA_V6ONLY) { /* an IPv6 address, or :: on IPV6_V6ONLY: IPv6 alone */
        struct sa6 a = ga6;
        if (r == GA_V6ONLY)
            memset(&a, 0, sizeof a);
        if (in6_is_v4mapped(a.a))
            return -EINVAL;             /* (IPV6_V6ONLY and a mapped address, as Linux) */
        if (s->lport)
            return -EINVAL;
        if (r == GA_V6 && !ip6_is_ours(a.a) && !s->o.freebind)
            return -EADDRNOTAVAIL;
        if (s->type == SOCK_STREAM && (r = landlock_net(LL_BIND_TCP, port)) < 0)
            return r;
        if (port && port < net_nif()->port_free && !capable(CAP_NET_BIND_SERVICE))
            return -EACCES;
        int any = in6_is_any(a.a);
        s->bound_port = port != 0;
        if (port)
            for (struct socket *o = sockets; o; o = o->next) {
                if (o == s || o->type != s->type || o->proto != s->proto || o->lport != port || o->net != s->net ||
                    !takes6(o))
                    continue;
                if (!(any || !o->in6 || in6_is_any(o->lip6) || in6_eq(o->lip6, a.a)))
                    continue;
                if ((o->listening || !s->reuseaddr || !o->reuseaddr) &&
                    ifs_meet(s, o) && !sock_shares(s, o))
                    return -EADDRINUSE;
            }
        else if (!s->o.late_port && !(port = ephemeral_port(s->type)))
            return -EADDRINUSE;         /* (none free, as Linux) */
        if (any) {
            s->ghost = 1;               /* (::, IPv6 alone: no IPv4 port taken) */
        } else {
            s->in6 = s->bound6 = 1;
            memcpy(s->lip6, a.a, 16);
            s->scope6 = a.scope;
        }
        s->lport = port;
        return 0;
    }
    if (s->type == SOCK_STREAM && (r = landlock_net(LL_BIND_TCP, port)) < 0)
        return r;                       /* (Landlock: port 0 needs its own rule, as Linux's) */
    if (port && port < net_nif()->port_free && !capable(CAP_NET_BIND_SERVICE))
        return -EACCES;                 /* the privileged ports */
    if (ip && !net_is_ours(ip) && !s->o.freebind && !((ip >> 28) == 14 && s->type != SOCK_STREAM))
        return -EADDRNOTAVAIL;
    if (s->lport)
        return -EINVAL;
    s->bound_port = port != 0;
    if (port) {
        for (struct socket *o = sockets; o; o = o->next)
            if (o != s && o->type == s->type && o->proto == s->proto && o->lport == port &&
                (!o->ghost && !o->in6 ? 1 : s->v6 && !ip) &&   /* (IPv6-only ones: only against a dual ::) */
                o->net == s->net &&
                (!o->lip || !ip || o->lip == ip) &&
                (o->listening || !s->reuseaddr || !o->reuseaddr) &&
                ifs_meet(s, o) && !sock_shares(s, o))
                return -EADDRINUSE;     /* (a stream: any holder of the port, as Linux, unless
                                           both share it by SO_REUSEADDR and it listens not:
                                           only listeners counted, the second audit's low list) */
    } else if (!s->o.late_port) {       /* (IP_BIND_ADDRESS_NO_PORT: connect finds one) */
        port = ephemeral_port(s->type);
        if (!port)
            return -EADDRINUSE;         /* (none free, as Linux) */
    }
    s->bound4 = ip != 0;
    s->lip = ip;
    s->lport = port;
    return 0;
}

long sys_listen(long fd, int backlog)
{
    int err;
    struct socket *s = fd_sock(fd, &err);
    if (!s)
        return err;
    if (s->domain == AF_UNIX)
        return unix_listen(s, backlog);
    if (s->type != SOCK_STREAM)
        return -EOPNOTSUPP;
    return tcp_listen(s, backlog);
}

long sys_accept4(long fd, uint64_t addr, uint64_t lenp, int flags)
{
    int err;
    struct socket *s = fd_sock(fd, &err);
    if (!s)
        return err;
    /* (looked at before a connection is taken; written after, by copies) */
    if (addr && !uvm_range_ok(current, lenp, 4))
        return -EFAULT;
    if (s->domain == AF_UNIX) {
        struct socket *c = unix_accept(s, nonblocking(fd), &err);
        if (!c)
            return err;
        long nfd = install_socket(c, flags);
        if (nfd >= 0 && addr)
            unix_getname(c, addr, lenp, 2);
        return nfd;
    }
    if (s->type != SOCK_STREAM)
        return -EOPNOTSUPP;
    struct tcb *t = tcp_accept(s, nonblocking(fd), &err);
    if (!t)
        return -err;
    struct socket *ns = sock_new(SOCK_STREAM, IPPROTO_TCP);
    if (!ns) {
        tcp_abandon(t);                 /* (it had stayed, no socket's and no listener's) */
        return -ENOMEM;
    }
    tcp_attach(t, ns);
    ns->v6 = s->v6;
    ns->reuseaddr = s->reuseaddr;       /* (as Linux's: the listener's, */
    ns->o = s->o;                       /*   the other options too) */
    ns->hlim6 = s->hlim6;
    long nfd = install_socket(ns, flags);
    if (nfd >= 0 && ns->in6)
        put_addr6(addr, lenp, ns->rip6, ns->rport, ns->scope6);
    else if (nfd >= 0)
        put_addr(ns, addr, lenp, ns->rip, ns->rport);
    return nfd;
}

/* connect to AF_UNSPEC: the socket has no peer any more, nor an address or
   port bind did not give it (Linux's __udp_disconnect; glibc's getaddrinfo
   tries address after address with one socket so; tcp_disconnect). A
   datagram socket's connect left its own address alone */
static int disconnect(struct socket *s)
{
    if (s->type == SOCK_STREAM) {
        int r = tcp_disconnect(s);
        if (r < 0)
            return r;
        if (!s->bound4)
            s->lip = 0;
        if (!s->bound6)
            memset(s->lip6, 0, 16);
    }
    s->connected = 0;
    s->rip = 0;
    s->rport = 0;
    memset(s->rip6, 0, 16);
    s->in6 = !in6_is_any(s->lip6);
    if (!s->in6)
        s->scope6 = 0;
    if (!s->bound_port)
        s->lport = 0;
    return 0;
}

long sys_connect(long fd, uint64_t addr, uint64_t len)
{
    int err;
    struct socket *s = fd_sock(fd, &err);
    if (!s)
        return err;
    if (s->domain == AF_UNIX)
        return unix_connect(s, addr, len, nonblocking(fd));
    if (s->domain == AF_NETLINK)
        return 0;                       /* to the kernel: the only peer */
    if (s->domain == AF_PACKET)
        return -EOPNOTSUPP;
    uint16_t family;
    if ((int32_t)len < 2 || (int32_t)len > 128)
        return -EINVAL;
    if (copy_from_user(&family, addr, 2))
        return -EFAULT;
    if (!family)                        /* AF_UNSPEC */
        return disconnect(s);
    uint32_t ip;
    uint16_t port;
    int r = get_dest(s, addr, len, &ip, &port);
    if (r < 0)
        return r;
    if (r == GA_V6) {
        struct sa6 a = ga6;
        if (in6_is_v4mapped(a.a) || (s->lip && !s->in6))
            return -ENETUNREACH;        /* (IPV6_V6ONLY to a mapped address; bound to an IPv4 one) */
        if (s->type == SOCK_STREAM && (r = landlock_net(LL_CONNECT_TCP, port)) < 0)
            return r;
        if (s->type == SOCK_STREAM)
            return tcp_connect6(s, a.a, a.scope, port, nonblocking(fd));
        uint8_t src[16];
        if (!ip6_src_for(a.a, a.scope ? (int)a.scope : tx_if6(s, a.a), src))
            return in6_is_ll(a.a) && !a.scope ? -EINVAL : -ENETUNREACH;
        if ((s->proto == IPPROTO_UDP || s->proto == IPPROTO_ICMPV6) && autoport(s) < 0)
            return -EAGAIN;
        s->in6 = 1;
        memcpy(s->rip6, a.a, 16);
        s->scope6 = a.scope;
        s->rport = port;
        s->connected = 1;
        return 0;
    }
    if (s->ghost || s->in6)
        return -ENETUNREACH;            /* (an IPv6-only socket to an IPv4 address) */
    if (s->type == SOCK_STREAM && (r = landlock_net(LL_CONNECT_TCP, port)) < 0)
        return r;
    if (s->type == SOCK_STREAM)
        return tcp_connect(s, ip, port, nonblocking(fd));
    if ((ip >> 28) != 14 && !net_is_broadcast(ip) && !net_is_ours(ip)) {    /* no way there: said now, as Linux */
        uint32_t hop;
        sock_tx_begin(s, ip);
        struct netdev *d = net_route(ip, &hop);
        sock_tx_end();
        if (!d)
            return net_noroute();
    }
    if (s->proto == IPPROTO_UDP && autoport(s) < 0)
        return -EAGAIN;
    s->rip = ip;
    s->rport = port;
    s->connected = 1;
    return 0;
}

long sys_getname(long fd, uint64_t addr, uint64_t lenp, int peer)
{
    int err;
    struct socket *s = fd_sock(fd, &err);
    if (!s)
        return err;
    /* the length, as Linux's move_addr_to_user: readable, not negative;
       with room for a name, the name's place must be writable (a null one
       too: EFAULT, the helpers below took no address as no copy) */
    int32_t ulen;
    if (get_user(ulen, lenp))
        return -EFAULT;
    if (ulen < 0)
        return -EINVAL;
    if (!addr && ulen > 0)
        return -EFAULT;
    if (s->domain == AF_UNIX)
        return unix_getname(s, addr, lenp, peer);
    if (s->domain == AF_NETLINK)
        return put_nl_addr(addr, lenp, peer ? 0 : s->lip);
    if (s->domain == AF_PACKET)
        return peer ? -EOPNOTSUPP : packet_getname(s, addr, lenp);
    if (s->in6 || s->ghost) {           /* IPv6 endpoints */
        if (peer) {
            if (!s->connected && !(s->tcb && s->rport))
                return -ENOTCONN;
            return put_addr6(addr, lenp, s->rip6, s->rport, s->scope6);
        }
        uint8_t l6[16];
        memcpy(l6, s->lip6, 16);
        if (in6_is_any(l6) && s->connected && s->in6)
            ip6_src_for(s->rip6, s->scope6 ? (int)s->scope6 : tx_if6(s, s->rip6), l6);
        return put_addr6(addr, lenp, l6, s->lport, s->scope6);
    }
    if (peer) {
        if (!s->connected && !(s->tcb && s->rport))
            return -ENOTCONN;
        return put_addr(s, addr, lenp, s->rip, s->rport);
    }
    uint32_t lip = s->lip;
    if (!lip && s->connected) {
        lip = sock_tx_begin(s, s->rip);
        sock_tx_end();
    }
    return put_addr(s, addr, lenp, lip, s->lport);
}

#define MSG_WAITALL  0x100
#define MSG_DONTWAIT 0x40
#define MSG_OOB 0x1

/* what a recv of urgent data answers: there is none. UDP's does not look at
   the flag, as Linux's: 0. (A send of it is refused, EOPNOTSUPP: Linux's
   answer but for TCP and UNIX streams, whose urgent data is not done here) */
static int no_oob(const struct socket *s)
{
    if (s->type == SOCK_STREAM)
        return -EINVAL;
    return s->domain == AF_INET && s->type == SOCK_DGRAM ? 0 : -EOPNOTSUPP;
}

/* sendto and recvfrom go through a kernel buffer, as sendmsg and recvmsg
   do: the protocols' send and receive then work on kernel memory, and a
   bad buffer is EFAULT, never a kill (ticket 0024). A stream goes in
   pieces of this; a datagram has to fit in one */
#define UBOUNCE 65536

static long send_k(struct socket *s, const char *b, uint64_t n, int nb, uint64_t addr,
                   uint64_t alen, int has_dst, uint32_t ip, uint16_t port)
{
    if (s->domain == AF_UNIX)
        return unix_send(s, b, n, nb, addr, alen);
    struct unix_cred own = { current->tgid, current->uid, current->gid };
    if (s->domain == AF_NETLINK)
        return s->proto == NETLINK_KOBJECT_UEVENT ? uevent_send(s, b, n, addr, alen, &own) :
               s->proto == NETLINK_USERSOCK ? usersock_send(s, b, n, addr, alen, &own) : nl_send(s, b, n);
    if (s->domain == AF_PACKET)
        return packet_send(s, b, n, addr, alen);
    return send_to(s, b, n, nb, has_dst, ip, port);
}

#define MSG_NOSIGNAL 0x4000

/* a send to a peer that is gone: SIGPIPE, unless the call said MSG_NOSIGNAL
   (sd-varlink's sends do: without it systemd-userdbd's workers died of
   the signal when a client left, and every user lookup waited it out) */
void sock_sigpipe(void)
{
    if (!current->nosigpipe)
        signal_send(current, SIGPIPE);
}

/* the kernel buffer a send goes through: a stream's in pieces of it, a datagram's whole */
static uint64_t piece_of(const struct socket *s)
{
    return s->domain != AF_NETLINK ? UBOUNCE : capable(CAP_NET_ADMIN) ? NL_MOST : RQ_BYTES - 32;
}

#define SEND_MOST 0x7ffff000u           /* a call's most, as Linux's MAX_RW_COUNT */
static long sendto_one(long fd, unsigned long buf, uint64_t n, int flags, uint64_t addr, uint64_t alen);

/* a datagram to get_addr's IPv6 address (ga6) */
static long send6(struct socket *s, const char *b, uint64_t n, uint16_t port)
{
    struct sa6 a = ga6;
    if (in6_is_v4mapped(a.a) || (s->lip && !s->in6))
        return -ENETUNREACH;
    if (s->shut_wr)
        return -EPIPE;
    if (s->proto == IPPROTO_ICMPV6)
        return icmp6_send(s, a.a, a.scope, b, n);
    if (s->type == SOCK_RAW)
        return raw6_send(s, a.a, a.scope, b, n);
    if (s->type != SOCK_DGRAM || s->proto != IPPROTO_UDP)
        return -EAFNOSUPPORT;
    return udp6_send(s, a.a, a.scope, port, b, n);
}

long sys_sendto(long fd, unsigned long buf, uint64_t n, int flags, uint64_t addr, uint64_t alen)
{
    int was = current->nosigpipe;
    current->nosigpipe = (flags & MSG_NOSIGNAL) != 0;
    long r = sendto_one(fd, buf, n, flags, addr, alen);
    current->nosigpipe = was;
    return r;
}

static long sendto_one(long fd, unsigned long buf, uint64_t n, int flags, uint64_t addr, uint64_t alen)
{
    int err;
    struct socket *s = fd_sock(fd, &err);
    if (!s)
        return err;
    if (addr && ((int32_t)alen < 0 || (int32_t)alen > 128))    /* (sockaddr_storage; a stream's too, as Linux) */
        return -EINVAL;
    if (flags & MSG_OOB)
        return -EOPNOTSUPP;
    int stream = s->type == SOCK_STREAM;
    uint64_t most = piece_of(s);
    if (!stream && n > most)
        return -EMSGSIZE;
    int nb = nonblocking(fd) || (flags & MSG_DONTWAIT);
    if (n && sock_tcp(s)) {             /* a TCP stream's: straight into its ring */
        struct seg v = { buf, n < SEND_MOST ? n : SEND_MOST };
        return tcp_send_user(s, &v, 1, v.len, nb);
    }
    char *tmp = kmalloc(n < most ? (n ? n : 1) : most);
    if (!tmp)
        return -ENOMEM;
    uint64_t done = 0;
    long r;
    do {
        uint64_t k = n - done < most ? n - done : most;
        if (copy_from_user(tmp, buf + done, k)) {
            r = -EFAULT;
            break;
        }
        if (!stream && addr && s->domain == AF_INET) {   /* (AF_INET6 too: v6) */
            uint32_t ip;
            uint16_t port;
            r = get_dest(s, addr, alen, &ip, &port);
            if (r == GA_V6)
                r = send6(s, tmp, k, port);
            else if (r > 0 || s->ghost || s->in6)
                r = -ENETUNREACH;
            else if (r == 0)
                r = send_k(s, tmp, k, nb, addr, alen, 1, ip, port);
        } else {
            r = send_k(s, tmp, k, nb, addr, alen, 0, 0, 0);
        }
        if (r <= 0)
            break;
        done += (uint64_t)r;
        if ((uint64_t)r < k)
            break;                      /* (a stream: what fitted) */
        current->nosigpipe = 1;         /* (part of it is sent: if the peer goes now, that is the answer) */
    } while (done < n);
    kfree(tmp);
    return done ? (long)done : r;
}

long sys_recvfrom(long fd, unsigned long buf, uint64_t n, int flags, unsigned long addr, unsigned long lenp)
{
    int err;
    struct socket *s = fd_sock(fd, &err);
    if (!s)
        return err;
    /* (looked at before anything is taken off a queue; written by a copy.
       A TCP stream's bytes thrown away need no place) */
    if (n && !((flags & MSG_TRUNC) && sock_tcp(s)) && !uvm_range_ok(current, buf, n))
        return -EFAULT;
    if ((flags & MSG_OOB) && (err = no_oob(s)))
        return err;
    int nb = nonblocking(fd) || (flags & MSG_DONTWAIT);
    struct dgram from;
    memset(&from, 0, sizeof from);     /* (a recv that ends early fills none of it: kernel stack otherwise) */
    struct unix_from ufrom;
    ufrom.known = 0, ufrom.namelen = 0;
    long r;
    char *tmp = 0;
    uint64_t room = n < UBOUNCE ? n : UBOUNCE;
    if (s->domain != AF_UNIX && s->type != SOCK_STREAM && !(flags & MSG_PEEK)) {
        /* a datagram: to the user straight from its queue entry, taken off
           first (ours then: the copy may sleep) */
        struct dgram *d;
        r = dgram_take(s, nb, &d);
        if (d) {
            uint64_t k = n < d->len ? n : d->len;
            memcpy(&from, d, sizeof from);
            r = (flags & MSG_TRUNC) ? (long)d->len : (long)k;
            if (k && copy_to_user(buf, d->data, k))
                r = -EFAULT;
            kfree(d);
        }
        goto got;
    }
    if (n && sock_tcp(s)) {             /* a TCP stream's: straight from its ring */
        struct seg v = { buf, n };
        r = tcp_recv_user(s, &v, 1, 0, n, nb, flags & (MSG_PEEK | MSG_TRUNC));
        if ((flags & (MSG_WAITALL | MSG_PEEK)) == MSG_WAITALL && !nb)
            while (r > 0 && (uint64_t)r < n) {
                long more = tcp_recv_user(s, &v, 1, (uint64_t)r, n - (uint64_t)r, 0, flags & MSG_TRUNC);
                if (more <= 0)
                    break;
                r += more;
            }
        goto got;
    }
    tmp = kmalloc(room ? room : 1);
    if (!tmp)
        return -ENOMEM;
    if (s->domain == AF_UNIX)
        r = unix_recv(s, tmp, room, nb, flags & (MSG_PEEK | MSG_TRUNC), &ufrom);
    else if (s->type == SOCK_STREAM)
        r = tcp_recv(s, tmp, room, nb, flags & MSG_PEEK);
    else
        r = dgram_recv(s, tmp, room, nb, flags & (MSG_PEEK | MSG_TRUNC), &from);
    if (r > 0 && copy_to_user(buf, tmp, (uint64_t)r < room ? (uint64_t)r : room))
        r = -EFAULT;
    if ((flags & (MSG_WAITALL | MSG_PEEK)) == MSG_WAITALL && s->type == SOCK_STREAM && !nb)
        while (r > 0 && (uint64_t)r < n) {      /* until all of it is there, the stream ends or a signal comes */
            uint64_t k = n - (uint64_t)r < room ? n - (uint64_t)r : room;
            long more = s->domain == AF_UNIX ? unix_recv(s, tmp, k, 0, 0, 0) : tcp_recv(s, tmp, k, 0, 0);
            if (more <= 0)
                break;
            if (copy_to_user(buf + (uint64_t)r, tmp, (uint64_t)more))
                r = -EFAULT;
            else
                r += more;
        }
    kfree(tmp);
got:
    if (r < 0 || !addr)
        return r;
    if (s->domain == AF_UNIX) {
        uint32_t len;                   /* (unix.c: the sender's name, or none) */
        if (get_user(len, lenp) == 0) {
            len = unix_sender(&ufrom, addr, len);
            put_user(len, lenp);
        }
    } else if (s->type == SOCK_STREAM) {
        put_addr(s, addr, lenp, s->rip, s->rport);
    } else if (s->domain == AF_NETLINK) {
        uint32_t sa[3] = { NL_FAMILY, from.nl_port, from.nl_groups };
        uint32_t len;
        if (get_user(len, lenp) == 0 && copy_to_user(addr, sa, len < 12 ? len : 12) == 0) {
            len = 12;
            put_user(len, lenp);
        }
    } else if (s->domain == AF_PACKET) {
        uint32_t len;
        uint8_t sa[32];
        if (get_user(len, lenp) == 0) {
            if (len > 20)
                len = 20;
            uint32_t full = packet_name(&from, sa, len);
            if (copy_to_user(addr, sa, len) == 0)
                put_user(full, lenp);
        }
    } else if (from.is6) {
        put_addr6(addr, lenp, from.src6, from.sport, from.scope6);
    } else if (s->in6) {
        put_addr6(addr, lenp, s->rip6, s->rport, s->scope6);
    } else {
        put_addr(s, addr, lenp, from.src, from.sport);
    }
    return r;
}

struct msghdr_k {
    uint64_t name;
    uint32_t namelen, pad;
    uint64_t iov;
    uint64_t iovlen;
    uint64_t control, controllen;
    int32_t flags, pad2;
};

#ifdef ARCH_SOL_SOCKET                  /* (as programs number it) */
#define SOL_SOCKET_K ARCH_SOL_SOCKET
#else
#define SOL_SOCKET_K 1
#endif
#define SCM_RIGHTS_K 1
#define SCM_MAX_FD   253                /* (Linux's limit per message) */
#define MSG_CTRUNC_K 0x08
#define MSG_CMSG_CLOEXEC_K 0x40000000

/* the user's struct msghdr (uabi.h), and recvmsg's answers into it */
static long msghdr_in(struct msghdr_k *m, unsigned long msg)
{
    uint8_t b[MSGHDR_SIZE];
    if (copy_from_user(b, msg, sizeof b))
        return -EFAULT;
    m->name = get_word(b);
    memcpy(&m->namelen, b + MSGHDR_NAMELEN, 4);
    m->iov = get_word(b + 2 * UWORD);
    m->iovlen = get_word(b + 3 * UWORD);
    m->control = get_word(b + 4 * UWORD);
    m->controllen = get_word(b + MSGHDR_CONTROLLEN);
    memcpy(&m->flags, b + MSGHDR_FLAGS, 4);
    if (m->name && (int32_t)m->namelen < 0)
        return -EINVAL;
    if (m->namelen > 128)
        m->namelen = 128;               /* (sockaddr_storage, as Linux) */
    return 0;
}

static void controllen_out(unsigned long msg, uint64_t n)
{
    uint8_t b[UWORD];
    put_word(b, n);
    copy_to_user(msg + MSGHDR_CONTROLLEN, b, sizeof b);
}

/* one control message after those there (m->controllen: so far), or MSG_CTRUNC */
static void cmsg_out(struct msghdr_k *m, uint64_t room, int level, int type, const void *data, uint64_t n)
{
    uint8_t c[64];
    memset(c, 0, sizeof c);
    cmsg_head(c, n, level, type);
    memcpy(c + CMSG_HDR, data, n);
    uint64_t at = m->controllen, k = CMSG_SPACE(n);
    if (room >= at + k && copy_to_user(m->control + at, c, k) == 0)
        m->controllen = at + k;
    else
        m->flags |= MSG_CTRUNC_K;
}

/* what a datagram's receiver asked to be told: when it came (SO_TIMESTAMP),
   where to and by what interface, its TTL and TOS */
static void rx_cmsgs(struct socket *s, struct msghdr_k *m, uint64_t room, struct dgram *d)
{
    if (s->o.stamp && d->at_sec) {
        int64_t frac = s->o.stamp == 35 || s->o.stamp == 64 ? d->at_ns : d->at_ns / 1000;
        uint8_t b[16];
        size_t w = s->o.stamp >= 63 ? 8 : UWORD;
        int32_t s4 = (int32_t)d->at_sec, f4 = (int32_t)frac;
        memcpy(b, w == 8 ? (void *)&d->at_sec : (void *)&s4, w);
        memcpy(b + w, w == 8 ? (void *)&frac : (void *)&f4, w);
        cmsg_out(m, room, SOL_SOCKET_K, s->o.stamp, b, 2 * w);
    }
    if (s->domain != AF_INET || !d->rx_if)
        return;
    int32_t ttl = d->rx_ttl, tos = d->rx_tos;
    if (!d->is6) {
        if (s->o.pktinfo) {             /* struct in_pktinfo: the interface, our address there, the destination */
            uint8_t b[12];
            struct netdev *in = netdev_by_index(d->rx_if);
            uint32_t dst = (uint32_t)d->rx_dst[0] << 24 | (uint32_t)d->rx_dst[1] << 16 | (uint32_t)d->rx_dst[2] << 8 |
                           d->rx_dst[3];
            uint32_t own = htonl(net_is_ours(dst) || !in ? dst : in->ip);
            memcpy(b, &d->rx_if, 4), memcpy(b + 4, &own, 4), memcpy(b + 8, d->rx_dst, 4);
            cmsg_out(m, room, 0, 8, b, sizeof b);
        }
        if (s->o.recvttl)
            cmsg_out(m, room, 0, 2, &ttl, 4);
        if (s->o.recvtos)
            cmsg_out(m, room, 0, 1, &d->rx_tos, 1);
        if (!s->o.pktinfo6 || !s->v6)
            return;
        uint8_t v4[4];                  /* (an AF_INET6 socket's IPv4 datagram: the mapped address) */
        memcpy(v4, d->rx_dst, 4);
        memset(d->rx_dst, 0, 10);
        d->rx_dst[10] = d->rx_dst[11] = 0xFF;
        memcpy(d->rx_dst + 12, v4, 4);
    }
    if (s->o.pktinfo6) {                /* struct in6_pktinfo */
        uint8_t b[20];
        memcpy(b, d->rx_dst, 16), memcpy(b + 16, &d->rx_if, 4);
        cmsg_out(m, room, 41, 50, b, sizeof b);
    }
    if (s->o.recvhlim6 && d->is6)
        cmsg_out(m, room, 41, 52, &ttl, 4);
    if (s->o.recvtclass6 && d->is6)
        cmsg_out(m, room, 41, 67, &tos, 4);
}

/* sendmsg's control messages for a datagram's packet into cm_tx (tx_done
   after the send): the source address and interface (IP_PKTINFO,
   IPV6_PKTINFO), TTL, TOS. What is not known is EINVAL, as Linux */
static void tx_done(void)
{
    memset(&cm_tx, 0, sizeof cm_tx);
}

static long tx_cmsg(struct socket *s, const struct msghdr_k *m)
{
    uint8_t c[256];
    if (!m->control || m->controllen < CMSG_HDR)
        return 0;
    if (m->controllen > sizeof c)
        return -ENOBUFS;
    if (copy_from_user(c, m->control, m->controllen))
        return -EFAULT;
    tx_done();
    cm_tx.on = 1, cm_tx.tos = -1;
    uint64_t len;
    for (uint64_t at = 0; at + CMSG_HDR <= m->controllen; at += (len + UWORD - 1) & ~(uint64_t)(UWORD - 1)) {
        int32_t level, type, v = 0;
        len = get_word(c + at);
        memcpy(&level, c + at + UWORD, 4);
        memcpy(&type, c + at + UWORD + 4, 4);
        if (len < CMSG_HDR || len > m->controllen - at)
            goto bad;
        uint64_t n = len - CMSG_HDR;
        const uint8_t *d = c + at + CMSG_HDR;
        if (n >= 4)
            memcpy(&v, d, 4);
        else if (n)
            v = d[0];
        if (level == 0 && type == 8 && n >= 12 && !s->in6) {
            uint32_t src;
            memcpy(&src, d + 4, 4);
            src = ntohl(src);
            if (src && !net_is_ours(src) && !s->o.freebind) {
                tx_done();
                return -ENETUNREACH;    /* (Linux's; IPv6's below is EINVAL) */
            }
            cm_tx.src = src, cm_tx.oif = v;
        } else if (level == 41 && type == 50 && n >= 20 && s->v6) {
            memcpy(cm_tx.src6, d, 16);
            memcpy(&cm_tx.oif, d + 16, 4);
            if (in6_is_v4mapped(cm_tx.src6)) {
                cm_tx.src = (uint32_t)d[12] << 24 | (uint32_t)d[13] << 16 | (uint32_t)d[14] << 8 | d[15];
                memset(cm_tx.src6, 0, 16);
                if (cm_tx.src && !net_is_ours(cm_tx.src) && !s->o.freebind)
                    goto bad;
            } else if (!in6_is_any(cm_tx.src6) && !ip6_is_ours(cm_tx.src6) && !s->o.freebind) {
                goto bad;
            }
        } else if (level == 0 && type == 2 && n >= 4 && v >= 1 && v <= 255) {
            cm_tx.ttl = v;
        } else if (level == 41 && type == 52 && n >= 4 && v >= -1 && v <= 255 && s->v6) {
            cm_tx.ttl = v < 0 ? 0 : v;
        } else if (((level == 0 && type == 1 && n) || (level == 41 && type == 67 && n >= 4 && s->v6)) && v >= -1 && v <= 255) {
            cm_tx.tos = v < 0 ? 0 : v;
        } else {
            goto bad;
        }
        if (cm_tx.oif && cm_tx.oif != 1 && !netdev_by_index(cm_tx.oif)) {
            tx_done();
            return -ENODEV;
        }
    }
    if (cm_tx.oif == 1)
        cm_tx.oif = 0;                  /* (lo: the routes find it) */
    return 0;
bad:
    tx_done();
    return -EINVAL;
}

/* may the caller say a message is from c (its pid as it sees it)? Its own
   ids, or with the capability another's (systemd-notify: its parent's).
   0, c's pid global then; as Linux's scm_check_creds */
static long scm_creds_ok(struct unix_cred *c)
{
    const struct proc *p = current;
    if ((c->pid != pid_vnr(p->tgid) && !capable(CAP_SYS_ADMIN)) ||
        (c->uid != p->uid && c->uid != p->euid && c->uid != p->suid && !capable(CAP_SETUID)) ||
        (c->gid != p->gid && c->gid != p->egid && c->gid != p->sgid && !capable(CAP_SETGID)))
        return -EPERM;
    if (c->pid <= 0 || !(c->pid = pid_global(c->pid)) || !proc_find(c->pid))
        return -ESRCH;
    return 0;
}

/* sendmsg's control messages, of AF_UNIX and netlink: the descriptors of
   an SCM_RIGHTS, held (*out; 0: none), and an SCM_CREDENTIALS (cr; the
   caller's own without one). Another SOL_SOCKET one is refused, other
   levels' are ignored, as Linux. Copied in whole before any descriptor is
   looked at */
static long take_rights(const struct msghdr_k *m, struct urights **out, struct unix_cred *cr)
{
    *out = 0;
    cr->pid = current->tgid;
    cr->uid = current->uid;
    cr->gid = current->gid;
    if (!m->control || m->controllen < CMSG_HDR)
        return 0;
    if (m->controllen > 4096)
        return -EFAULT;
    uint8_t *c = kmalloc(m->controllen);
    if (!c)
        return -ENOMEM;
    long e = 0;
    if (copy_from_user(c, m->control, m->controllen)) {
        e = -EFAULT;
        goto out;
    }
    for (uint64_t at = 0; at + CMSG_HDR <= m->controllen;) {
        uint64_t len;
        int32_t level, type;
        len = get_word(c + at);
        memcpy(&level, c + at + UWORD, 4);
        memcpy(&type, c + at + UWORD + 4, 4);
        if (len < CMSG_HDR || len > m->controllen - at) {
            e = -EINVAL;
            break;
        }
        if (level == SOL_SOCKET_K && type == SCM_RIGHTS_K) {
            int n = (int)((len - CMSG_HDR) / 4);
            if (n > SCM_MAX_FD || *out) {
                e = -EINVAL;
                break;
            }
            struct urights *r = kmalloc(sizeof *r + (size_t)n * sizeof(struct file *));
            if (!r) {
                e = -ENOMEM;
                break;
            }
            r->next = 0;
            r->at = 0;
            r->end = 0;
            r->n = 0;
            r->charged = 0;
            r->uid = 0;
            for (int i = 0; i < n; i++) {
                int32_t fd;
                memcpy(&fd, c + at + CMSG_HDR + 4 * i, 4);
                struct file *f = fd_get_raw(fd);
                if (!f) {
                    urights_free(r);
                    e = -EBADF;
                    goto out;
                }
                f->refs++;
                r->f[r->n++] = f;
            }
            if ((e = urights_charge(r)) < 0) {
                urights_free(r);
                break;
            }
            *out = r;
        } else if (level == SOL_SOCKET_K && type == 2) {        /* SCM_CREDENTIALS */
            if (len != CMSG_HDR + 12) {
                e = -EINVAL;
                break;
            }
            memcpy(cr, c + at + CMSG_HDR, 12);
            if ((e = scm_creds_ok(cr)) < 0)
                break;
        } else if (level == SOL_SOCKET_K) {
            e = -EINVAL;
            break;
        }
        at += (len + UWORD - 1) & ~(uint64_t)(UWORD - 1);
    }
out:
    kfree(c);
    if (e < 0 && *out) {                /* (a second SCM_RIGHTS, or a bad header after one) */
        urights_free(*out);
        *out = 0;
    }
    return e;
}

/* recvmsg: the descriptors that came, new in this process, as one
   SCM_RIGHTS message in the control buffer (what does not fit is closed:
   MSG_CTRUNC) */
static void give_rights(struct msghdr_k *m, uint64_t room, struct urights *r, int flags)
{
    int fit = room >= CMSG_HDR ? (int)((room - CMSG_HDR) / 4) : 0;
    if (fit > r->n)
        fit = r->n;
    /* (looked at before the descriptors are made; written by copies after) */
    if (fit && !uvm_range_ok(current, m->control, CMSG_HDR + 4 * (uint64_t)fit))
        fit = 0;
    int k = 0;
    int32_t *fds = fit ? kmalloc(4 * (size_t)fit) : 0;
    if (!fds)
        fit = 0;
    for (int i = 0; i < r->n; i++) {
        int fd = i < fit ? fd_install(r->f[i], 0, flags & MSG_CMSG_CLOEXEC_K) : -1;
        if (fd >= 0) {
            fds[k++] = fd;
            r->f[i] = 0;                /* (the descriptor holds it now) */
        }
    }
    if (k < r->n) {
        m->flags |= MSG_CTRUNC_K;
        if (kprintf_ratelimit())        /* (the receiver loses descriptors: say so, it is rarely meant) */
            kprintf("rainyday: pid %d (%s): %d of %d passed descriptors given (control room %llu%s)\n",
                    current->pid, current->name, k, r->n, (unsigned long long)room,
                    fit < r->n ? "" : ", no descriptor free");
    }
    if (k) {
        uint8_t h[CMSG_HDR];
        cmsg_head(h, 4 * (uint64_t)k, SOL_SOCKET_K, SCM_RIGHTS_K);
        if (copy_to_user(m->control, h, sizeof h) == 0 &&
            copy_to_user(m->control + CMSG_HDR, fds, 4 * (uint64_t)k) == 0) {
            uint64_t space = CMSG_SPACE(4 * (uint64_t)k);
            m->controllen = space < room ? space : room;
        } else {
            m->flags |= MSG_CTRUNC_K;   /* (unmapped since it was looked at) */
        }
    }
    kfree(fds);
    int n = 0;
    for (int i = 0; i < r->n; i++)
        if (r->f[i])
            r->f[n++] = r->f[i];
    r->n = n;
    urights_free(r);
}

/* sendmsg/recvmsg: one datagram from or into the gathered iovecs. The
   msghdr and the iovecs are copied in once; recvmsg's answers (namelen,
   controllen, flags) are written back at the end */
static long msg_one(long fd, unsigned long msg, int flags, int recv);

long sys_msg(long fd, unsigned long msg, int flags, int recv)
{
    if (recv)
        return msg_one(fd, msg, flags, recv);
    int was = current->nosigpipe;
    current->nosigpipe = (flags & MSG_NOSIGNAL) != 0;
    long r = msg_one(fd, msg, flags, recv);
    current->nosigpipe = was;
    return r;
}

/* a sockaddr_in or sockaddr_in6 (28 bytes of room); its length */
static uint32_t err_addr(uint8_t *to, int is6, uint32_t a, const uint8_t *a6, uint16_t port)
{
    uint16_t fam = is6 ? 10 : AF_INET, p = htons(port);
    memset(to, 0, 28);
    memcpy(to, &fam, 2), memcpy(to + 2, &p, 2);
    a = htonl(a);
    memcpy(to + (is6 ? 8 : 4), is6 ? a6 : (const uint8_t *)&a, is6 ? 16 : 4);
    return is6 ? 28 : 16;
}

/* recvmsg(MSG_ERRQUEUE): the oldest error: the datagram it was about (its quoted start) into the buffers, where
   it went as the name, IP_RECVERR's or IPV6_RECVERR's control message (sock_extended_err, then the offender's address) */
static long errq_recv(struct socket *s, struct msghdr_k *m, unsigned long msg, const uint64_t *iov, char *tmp,
                      uint64_t total)
{
    struct errq *e = s->eq_head;
    if (!e)
        return -EAGAIN;
    s->eq_head = e->next;
    if (!s->eq_head)
        s->eq_tail = 0;
    s->eq_count--;
    s->err = s->eq_head ? (int)s->eq_head->ee_errno : 0;    /* (as Linux: the next one's, else none) */
    uint64_t got = e->len < total ? e->len : total, off = 0;
    memcpy(tmp, e->data, got);
    long r = (long)got;
    for (uint64_t i = 0; i < m->iovlen && off < got; i++) {
        uint64_t k = iov[i * 2 + 1] < got - off ? iov[i * 2 + 1] : got - off;
        if (copy_to_user(iov[i * 2], tmp + off, k)) {
            r = -EFAULT;
            break;
        }
        off += k;
    }
    uint32_t flags = 0x2000 | (e->len > total ? MSG_TRUNC : 0);     /* MSG_ERRQUEUE */
    if (r >= 0 && m->name) {
        uint8_t sa[28];
        uint32_t n = err_addr(sa, e->is6, e->dst, e->dst6, e->dport);
        copy_to_user(m->name, sa, m->namelen < n ? m->namelen : n);
        m->namelen = n;
        put_user(m->namelen, msg + MSGHDR_NAMELEN);
    }
    uint8_t c[16 + 28];                 /* sock_extended_err, then a sockaddr_in or sockaddr_in6 */
    memset(c, 0, sizeof c);
    uint32_t no = (uint32_t)errno_out((int)e->ee_errno);
    memcpy(c, &no, 4);
    c[4] = e->origin, c[5] = e->type, c[6] = e->code;
    memcpy(c + 8, &e->info, 4);
    uint32_t clen = 16 + err_addr(c + 16, e->is6, e->offender, e->offender6, 0);
    uint64_t room = m->control ? m->controllen : 0;
    m->controllen = 0;
    m->flags = (int32_t)flags;
    if (r >= 0)
        cmsg_out(m, room, e->is6 ? 41 : 0, e->is6 ? 25 : 11, c, clen);  /* IP_RECVERR, IPV6_RECVERR */
    controllen_out(msg, m->controllen);
    put_user(m->flags, msg + MSGHDR_FLAGS);
    kfree(e);
    return r;
}

static long msg_one(long fd, unsigned long msg, int flags, int recv)
{
    struct msghdr_k mh, *m = &mh;
    long in = msghdr_in(m, msg);
    if (in)
        return in;
    if (m->iovlen > 1024)               /* UIO_MAXIOV */
        return -EMSGSIZE;
    uint64_t *iov = kmalloc(m->iovlen ? m->iovlen * 16 : 1);
    if (!iov)
        return -ENOMEM;
    if (copy_from_user(iov, m->iov, m->iovlen * IOVEC_SIZE)) {
        kfree(iov);
        return -EFAULT;
    }
    IOVECS_WIDEN(iov, m->iovlen);
    uint64_t total = 0;
    for (uint64_t i = 0; i < m->iovlen; i++)
        total += iov[i * 2 + 1];
    if (total > SEND_MOST)
        total = SEND_MOST;
    uint64_t asked = total;
    int no;
    struct socket *ts = fd_sock(fd, &no);
    int tcp = ts && sock_tcp(ts) && !(recv && (flags & 0x2000));    /* (to and from its ring, no buffer) */
    uint64_t most = ts && !recv ? piece_of(ts) : UBOUNCE;
    if (!tcp && total > most)
        total = most;                   /* (a stream's in pieces of this) */
    char *tmp = kmalloc(total && !tcp ? total : 1);
    if (!tmp) {
        kfree(iov);
        return -ENOMEM;
    }
    long r;
    if (recv) {
        int err;
        struct socket *s = fd_sock(fd, &err);
        if (!s) {
            r = err;
            goto out;
        }
        if ((flags & 0x2000) && s->domain == AF_INET) {    /* MSG_ERRQUEUE: an ICMP error kept (IP_RECVERR) */
            r = errq_recv(s, m, msg, iov, tmp, total);
            goto out;
        }
        if ((flags & MSG_OOB) && (r = no_oob(s)))
            goto out;
        int nb = nonblocking(fd) || (flags & MSG_DONTWAIT);
        struct dgram from;
        memset(&from, 0, sizeof from);
        from.src = s->rip;
        from.sport = s->rport;
        struct unix_from ufrom;
        ufrom.known = 0, ufrom.namelen = 0;
        struct urights *rights = 0;
        struct dgram *took = 0;
        const char *data = tmp;
        if (s->domain == AF_UNIX)
            r = unix_recvmsg(s, tmp, total, nb, (flags & MSG_PEEK) | MSG_TRUNC, &rights, &ufrom);  /* (cut: msg_flags says) */
        else if (s->type == SOCK_STREAM)        /* (straight from its ring) */
            r = tcp_recv_user(s, (const struct seg *)iov, (long)m->iovlen, 0, total, nb,
                              flags & (MSG_PEEK | MSG_TRUNC));
        else if (!(flags & MSG_PEEK)) {
            /* a datagram: scattered to the user straight from its queue
               entry, taken off first (ours then: the copies may sleep) */
            r = dgram_take(s, nb, &took);
            if (took) {
                memcpy(&from, took, sizeof from);
                r = (long)took->len;    /* (its whole length: msg_flags' MSG_TRUNC below, as before) */
                data = (const char *)took->data;
            }
        } else
            r = dgram_recv(s, tmp, total, nb, (flags & MSG_PEEK) | MSG_TRUNC, &from);
        int waitall = (flags & (MSG_WAITALL | MSG_PEEK)) == MSG_WAITALL && s->type == SOCK_STREAM && !nb;
        if (waitall && s->domain != AF_UNIX)
            while (r > 0 && (uint64_t)r < total) {
                long more = tcp_recv_user(s, (const struct seg *)iov, (long)m->iovlen, (uint64_t)r,
                                          total - (uint64_t)r, 0, flags & MSG_TRUNC);
                if (more <= 0)
                    break;
                r += more;
            }
        uint32_t src = from.src;
        uint16_t sport = from.sport;
        uint64_t got = r > 0 && (uint64_t)r > total ? total : (uint64_t)(r > 0 ? r : 0);
        if (got && !tcp && seg_copy((const struct seg *)iov, (long)m->iovlen, 0, (char *)data, got, 1))
            r = -EFAULT;
        while (waitall && s->domain == AF_UNIX && r > 0 && (uint64_t)r < asked && !rights) {
            uint64_t k = asked - (uint64_t)r < total ? asked - (uint64_t)r : total;
            long more = unix_recvmsg(s, tmp, k, 0, 0, &rights, 0);
            if (more <= 0)
                break;
            r = seg_copy((const struct seg *)iov, (long)m->iovlen, (uint64_t)r, tmp, (uint64_t)more, 1) ? -EFAULT
                                                                                                        : r + more;
        }
        if (waitall)
            total = asked;              /* (a stream is never cut) */
        kfree(took);
        took = 0;
        int named = r >= 0 && m->name;
        if (named && s->domain == AF_UNIX) {
            m->namelen = unix_sender(&ufrom, m->name, m->namelen);
        } else if (named && s->domain == AF_NETLINK) {
            uint32_t sa[3] = { NL_FAMILY, from.nl_port, from.nl_groups };
            copy_to_user(m->name, sa, m->namelen < 12 ? m->namelen : 12);
            m->namelen = 12;
        } else if (named && s->domain == AF_PACKET) {
            uint32_t room = m->namelen < 20 ? m->namelen : 20;
            uint8_t sa[32];
            uint32_t full = packet_name(&from, sa, room);
            if (copy_to_user(m->name, sa, room) == 0)
                m->namelen = full;
        } else if (named && (from.is6 || s->in6)) {
            uint8_t a6[28];
            memset(a6, 0, sizeof a6);
            a6[CPU_BIG_ENDIAN] = 10;
            a6[2] = (uint8_t)(sport >> 8), a6[3] = (uint8_t)sport;
            memcpy(a6 + 8, from.is6 ? from.src6 : s->rip6, 16);
            uint32_t sc = from.is6 ? from.scope6 : s->scope6;
            memcpy(a6 + 24, &sc, 4);
            copy_to_user(m->name, a6, m->namelen < 28 ? m->namelen : 28);
            m->namelen = 28;
        } else if (named && s->v6) {
            uint8_t a6[28];
            uint32_t full = name6(a6, src, sport);
            copy_to_user(m->name, a6, m->namelen < full ? m->namelen : full);
            m->namelen = full;
        } else if (named) {
            struct sockaddr_in_k sa;
            memset(&sa, 0, sizeof sa);
            sa.family = AF_INET;
            sa.port = htons(sport);
            sa.addr = htonl(src);
            copy_to_user(m->name, &sa, m->namelen < sizeof sa ? m->namelen : (uint32_t)sizeof sa);
            m->namelen = sizeof sa;
        }
        uint64_t room = m->controllen;
        m->controllen = 0;
        m->flags = r > 0 && (uint64_t)r > total ? MSG_TRUNC : 0;
        if (rights)
            give_rights(m, m->control ? room : 0, rights, flags);
        if (r >= 0 && s->domain == AF_UNIX && s->passcred) {
            /* a datagram's sender; a stream's bytes' writer (marked where it
               changed, as Linux's pieces each carry theirs); else its peer */
            from.cr_pid = pid_vnr(ufrom.known ? ufrom.pid : s->peer_pid);
            from.cr_uid = ufrom.known ? ufrom.uid : s->peer_uid;
            from.cr_gid = ufrom.known ? ufrom.gid : s->peer_gid;
        }
        if (r >= 0 && (s->domain == AF_NETLINK || s->domain == AF_UNIX) && s->passcred && m->control) {
            /* SCM_CREDENTIALS: struct cmsghdr, then struct ucred (pid, uid,
               gid). libudev ignores a hotplug event without it */
            uint32_t c[3] = { (uint32_t)from.cr_pid, from.cr_uid, from.cr_gid };
            cmsg_out(m, room, SOL_SOCKET_K, 2, c, sizeof c);    /* (after an SCM_RIGHTS) */
        }
        if (r >= 0 && s->domain == AF_NETLINK && s->nl_pktinfo && m->control) {
            /* struct cmsghdr, then struct nl_pktinfo (the group's number,
               0 for an answer); after what is there */
            uint32_t g = 0;
            for (uint32_t b = from.nl_groups; b; b >>= 1)
                g++;                                    /* (one bit: its number) */
            cmsg_out(m, room, 270, 3, &g, sizeof g);    /* SOL_NETLINK, NETLINK_PKTINFO */
        }
        if (ufrom.known)
            from.at_sec = ufrom.at_sec, from.at_ns = ufrom.at_ns;
        if (r >= 0 && m->control && s->type != SOCK_STREAM)
            rx_cmsgs(s, m, room, &from);
        if (r >= 0 && s->domain == AF_PACKET && s->auxdata && m->control) {
            /* struct cmsghdr, then struct tpacket_auxdata */
            uint8_t c[20];
            memset(c, 0, sizeof c);
            uint32_t aux[3];
            aux[0] = 1;                             /* tp_status: TP_STATUS_USER */
            aux[1] = (uint32_t)r;                   /* tp_len */
            aux[2] = (uint32_t)(r > 0 && (uint64_t)r > total ? total : (uint64_t)r);
            memcpy(c, aux, sizeof aux);
            uint16_t offs[2];
            offs[0] = s->type == SOCK_RAW ? 0 : ETH_HLEN;  /* tp_mac */
            offs[1] = ETH_HLEN;                     /* tp_net */
            memcpy(c + 12, offs, sizeof offs);
            cmsg_out(m, room, 263, 8, c, sizeof c);     /* SOL_PACKET, PACKET_AUXDATA */
        }
        if (named)
            put_user(m->namelen, msg + MSGHDR_NAMELEN);
        controllen_out(msg, m->controllen);
        put_user(m->flags, msg + MSGHDR_FLAGS);
        if (r > 0 && (uint64_t)r > total && !(flags & MSG_TRUNC))
            r = (long)total;            /* (what was read, unless the whole length is asked) */
    } else {
        if (ts && (flags & MSG_OOB)) {
            r = -EOPNOTSUPP;
            goto out;
        }
        if (total && tcp) {             /* a TCP stream's: straight into its ring, all of it */
            r = tcp_send_user(ts, (const struct seg *)iov, (long)m->iovlen, total, nonblocking(fd) || (flags & MSG_DONTWAIT));
            goto out;
        }
        if (total && seg_copy((const struct seg *)iov, (long)m->iovlen, 0, tmp, total, 0)) {
            r = -EFAULT;
            goto out;
        }
        /* tmp is kernel memory, as the protocols' send wants */
        int err;
        struct socket *s = fd_sock(fd, &err);
        if (!s) {
            r = err;
            goto out;
        }
        if (asked > total && s->type != SOCK_STREAM) {
            r = -EMSGSIZE;              /* (a datagram goes whole or not at all) */
            goto out;
        }
        int nb = nonblocking(fd) || (flags & MSG_DONTWAIT);
        struct urights *rights = 0;
        struct unix_cred cr;
        if ((s->domain == AF_UNIX || s->domain == AF_NETLINK) && (r = take_rights(m, &rights, &cr)) < 0)
            goto out;
        if (rights && s->domain != AF_UNIX) {
            urights_free(rights);       /* (descriptors go over AF_UNIX alone) */
            r = -EINVAL;
            goto out;
        }
        if (s->domain == AF_UNIX) {
            r = unix_sendmsg(s, tmp, total, nb, m->name, m->namelen, rights, &cr);
            /* a stream's rest: until one is not sent whole (the descriptors went with the first) */
            for (int whole = r > 0 && (uint64_t)r == total; whole && (uint64_t)r < asked;) {
                uint64_t k = asked - (uint64_t)r < total ? asked - (uint64_t)r : total;
                if (seg_copy((const struct seg *)iov, (long)m->iovlen, (uint64_t)r, tmp, k, 0))
                    break;
                current->nosigpipe = 1;
                long more = unix_sendmsg(s, tmp, k, nb, 0, 0, 0, &cr);
                if (more <= 0)
                    break;
                r += more;
                whole = (uint64_t)more == k;
            }
        } else if (s->domain == AF_NETLINK) {
            r = s->proto == NETLINK_USERSOCK ? usersock_send(s, tmp, total, m->name, m->namelen, &cr) :
                s->proto == NETLINK_KOBJECT_UEVENT ? uevent_send(s, tmp, total, m->name, m->namelen, &cr)
                                                    : nl_send(s, tmp, total);
        } else if (s->domain == AF_PACKET) {
            r = packet_send(s, tmp, total, m->name, m->namelen);
        } else if (m->name && s->type != SOCK_STREAM) {
            uint32_t ip;
            uint16_t port;
            r = get_dest(s, m->name, m->namelen, &ip, &port);
            struct sa6 a6 = ga6;        /* (tx_cmsg's copy may sleep, and another's send write ga6) */
            long c = r < 0 ? 0 : tx_cmsg(s, m);
            ga6 = a6;
            if (c < 0)
                r = c;
            else if (r == GA_V6)
                r = send6(s, tmp, total, port);
            else if (r > 0 || s->ghost || s->in6)
                r = -ENETUNREACH;
            else if (r == 0)
                r = send_to(s, tmp, total, nb, 1, ip, port);
            tx_done();
        } else {
            r = s->type != SOCK_STREAM ? tx_cmsg(s, m) : 0;
            if (r == 0)
                r = send_to(s, tmp, total, nb, 0, 0, 0);
            if (s->type != SOCK_STREAM)
                tx_done();
        }
    }
out:
    kfree(tmp);
    kfree(iov);
    return r;
}

long sys_shutdown(long fd, int how)
{
    int err;
    struct socket *s = fd_sock(fd, &err);
    if (!s)
        return err;
    if (how < 0 || how > 2)
        return -EINVAL;
    if (s->domain == AF_UNIX) {
        unix_shutdown(s, how);
    } else if (s->type == SOCK_STREAM) {
        return tcp_shutdown(s, how);
    } else if (s->domain != AF_INET) {
        return -EOPNOTSUPP;             /* (netlink, packet) */
    } else {
        if (how != 1)
            s->shut_rd = 1;
        if (how != 0)
            s->shut_wr = 1;
        wakeup(s);
        sock_poll_wake(s);
        return s->connected ? 0 : -ENOTCONN;    /* (a sleeping reader is told all the same, as on Linux) */
    }
    return 0;
}

#define SOL_SOCKET 1
#define SO_TYPE    3
#define SO_ERROR   4
#define SO_RCVBUF  8
#define SO_SNDBUF  7
#define SO_PEERCRED 17
#define SO_PEERSEC 31
#define SO_PEERPIDFD 77
#define SO_ACCEPTCONN 30
#define SO_DOMAIN  39
#define SO_PROTOCOL 38

#define SO_ATTACH_FILTER 26
#define SO_DETACH_FILTER 27
#define IPPROTO_IP   0
#define IP_HDRINCL   3
#define SOL_PACKET   263
#define PACKET_AUXDATA 8

/* SO_RCVTIMEO, SO_SNDTIMEO (a struct timeval), and with 64-bit times
   whatever the program's words are (wide) */
static uint64_t *timeo_opt(struct socket *s, int opt, int *wide)
{
    *wide = opt == 66 || opt == 67;
    return opt == 20 || opt == 66 ? &s->rcvtimeo : opt == 21 || opt == 67 ? &s->sndtimeo : 0;
}

/* the options that change what Rainyday does; the rest are accepted */
long sys_setsockopt(long fd, int level, int opt, unsigned long val, uint64_t len)
{
#ifdef ARCH_OWN_ABI
    opt = arch_sockopt(level, opt);
#endif
    int err;
    struct socket *s = fd_sock(fd, &err);
    if (!s)
        return err;
    int32_t v = 0;
    if (len >= 4 && get_user(v, val))
        return -EFAULT;
    int wide;
    uint64_t *timeo = level == SOL_SOCKET ? timeo_opt(s, opt, &wide) : 0;
    if (timeo) {
        uint8_t b[16];
        int64_t sec, us;
        size_t w = wide ? 8 : UWORD;
        if (len < 2 * w)
            return -EINVAL;
        if (copy_from_user(b, val, 2 * w))
            return -EFAULT;
        if (w == 8) {
            memcpy(&sec, b, 8), memcpy(&us, b + 8, 8);
        } else {
            int32_t s4, u4;
            memcpy(&s4, b, 4), memcpy(&u4, b + 4, 4);
            sec = s4, us = u4;
        }
        if (us < 0 || us >= 1000000)
            return -EDOM;
        if (sec > (int64_t)(1ull << 40))
            sec = us = 0;               /* (for ever) */
        *timeo = sec < 0 ? 1 : (uint64_t)sec * HZ + ((uint64_t)us * HZ + 999999) / 1000000;
        return 0;
    }
    if (level == 41 && s->v6) {         /* IPPROTO_IPV6 */
        if (opt == 25) {                /* IPV6_RECVERR */
            if (len < 4)
                return -EINVAL;
            s->recverr6 = v != 0;
            errq_off(s);
            return 0;
        }
        if (opt == 26) {                /* IPV6_V6ONLY: before bind */
            if (len < 4)
                return -EINVAL;
            if (s->lport)
                return -EINVAL;
            s->v6only = v != 0;
            return 0;
        }
        if (opt == 16) {                /* IPV6_UNICAST_HOPS: -1 the default */
            if (len < 4 || v < -1 || v > 255)
                return -EINVAL;
            s->hlim6 = v < 0 ? 0 : v;
            if (s->type == SOCK_STREAM)
                tcp_opts_changed(s);
            return 0;
        }
        if (opt == 20 || opt == 21) {   /* IPV6_JOIN_GROUP, IPV6_LEAVE_GROUP: struct ipv6_mreq */
            uint8_t mr[20];
            if (len < 20)
                return -EINVAL;
            if (copy_from_user(mr, val, 20))
                return -EFAULT;
            int idx;
            memcpy(&idx, mr + 16, 4);
            if (!in6_is_mc(mr))
                return -EINVAL;
            if (idx && idx != 1 && !netdev_by_index(idx))
                return -ENODEV;
            for (int i = 0; i < 8; i++)
                if (s->mc6[i].used && in6_eq(s->mc6[i].g, mr) && s->mc6[i].index == idx) {
                    if (opt == 21)
                        s->mc6[i].used = 0;
                    return opt == 20 ? -EADDRINUSE : 0;
                }
            if (opt == 21)
                return -EADDRNOTAVAIL;
            for (int i = 0; i < 8; i++)
                if (!s->mc6[i].used) {
                    memcpy(s->mc6[i].g, mr, 16);
                    s->mc6[i].index = idx;
                    s->mc6[i].used = 1;
                    return 0;
                }
            return -ENOBUFS;            /* (eight a socket, here) */
        }
        if (opt == 7 && s->type == SOCK_RAW) {      /* IPV6_CHECKSUM: an offset (even), -1 none */
            if (len < 4 || (v >= 0 && (v & 1)) || s->proto == IPPROTO_ICMPV6)
                return -EINVAL;
            s->csum6 = v < 0 ? -1 : v;
            return 0;
        }
        if (opt == 23 || opt == 62) {   /* IPV6_MTU_DISCOVER (DONT..OMIT), IPV6_DONTFRAG */
            if (len < 4 || v < 0 || (opt == 23 && v > 5))
                return -EINVAL;
            if (opt == 23)
                s->pmtudisc6 = (uint8_t)v;
            else
                s->dontfrag6 = v != 0;
            return 0;
        }
        if (opt == 17) {                /* IPV6_MULTICAST_IF */
            if (len < 4)
                return -EINVAL;
            if (v && !netdev_by_index(v))
                return -ENODEV;
            s->mcif6 = v;
            return 0;
        }
        if (opt == 18) {                /* IPV6_MULTICAST_HOPS: -1 the default (1) */
            if (len < 4 || v < -1 || v > 255)
                return -EINVAL;
            s->mchops6 = v <= 0 ? 0 : v;
            return 0;
        }
        return sockopt_set(s, level, opt, val, len);
    }
    if (level == 58 && s->v6 && s->type == SOCK_RAW && s->proto == IPPROTO_ICMPV6) {
        if (opt != 1)                   /* ICMP6_FILTER */
            return -ENOPROTOOPT;
        if (len < 32)
            return -EINVAL;
        return copy_from_user(s->icmp6_filter, val, 32) ? -EFAULT : 0;
    }
    if (level == 41)
        return -ENOPROTOOPT;
    if (level == SOL_SOCKET && opt == 44) {     /* SO_LOCK_FILTER: as Linux's, once set it stays (dhcpcd's BPF sockets) */
        if (len < 4)
            return -EINVAL;
        if (s->filter_locked && !v)
            return -EPERM;              /* (locking again is fine) */
        s->filter_locked = v != 0;
        return 0;
    }
    if (level == SOL_SOCKET && (opt == SO_ATTACH_FILTER || opt == SO_DETACH_FILTER) && s->filter_locked)
        return -EPERM;
    if (level == SOL_SOCKET && opt == SO_ATTACH_FILTER)
        return sock_attach_filter(s, val, len);
    if (level == 270 && opt == 3 && s->domain == AF_NETLINK) {
        /* NETLINK_PKTINFO: sd-netlink tells a notification from an answer
           by the group it came to (without, it drops them) */
        if (len < 4)
            return -EINVAL;
        s->nl_pktinfo = v != 0;
        return 0;
    }
    if (level == 270 && (opt == 1 || opt == 2) && s->domain == AF_NETLINK) {
        /* SOL_NETLINK, NETLINK_ADD_MEMBERSHIP / DROP: group v (1..32 kept;
           higher ones have nothing sent to them here) */
        if (len < 4)
            return -EINVAL;
        if (v < 1 || v > 32)
            return v < 1 ? -EINVAL : 0;
        uint32_t bit = 1u << (v - 1);
        s->nl_groups = opt == 1 ? s->nl_groups | bit : s->nl_groups & ~bit;
        return 0;
    }
    if (level == SOL_SOCKET && opt == SO_DETACH_FILTER) {
        if (!s->filter)
            return -ENOENT;
        kfree(s->filter);
        s->filter = 0;
        s->filter_len = 0;
        return 0;
    }
    if (level == IPPROTO_IP && opt == 10 && s->domain == AF_INET) {   /* IP_MTU_DISCOVER: DONT..OMIT */
        if (len < 4 || v < 0 || v > 5)
            return -EINVAL;
        s->pmtudisc4 = (uint8_t)v;
        return 0;
    }
    if (level == IPPROTO_IP && opt == 11) {     /* IP_RECVERR: ICMP errors queued (recvmsg MSG_ERRQUEUE) */
        if (s->domain != AF_INET)
            return -ENOPROTOOPT;
        if (len < 4)
            return -EINVAL;
        s->recverr = v != 0;
        errq_off(s);
        return 0;
    }
    if (level == IPPROTO_IP && opt == IP_HDRINCL) {
        if (s->domain != AF_INET || s->type != SOCK_RAW)
            return -ENOPROTOOPT;
        if (len < 4)
            return -EINVAL;
        s->hdrincl = v != 0;
        return 0;
    }
    if (level == SOL_SOCKET && opt == 36) {     /* SO_MARK: CAP_NET_ADMIN, as Linux */
        if (len < 4)
            return -EINVAL;
        if (!capable(CAP_NET_ADMIN))
            return -EPERM;
        s->mark = (uint32_t)v;
        return 0;
    }
    if (level == SOL_SOCKET && opt == 2) {      /* SO_REUSEADDR */
        if (len < 4)
            return -EINVAL;
        s->reuseaddr = v != 0;
        return 0;
    }
    if (level == SOL_SOCKET && opt == 6) {      /* SO_BROADCAST */
        if (len < 4)
            return -EINVAL;
        s->broadcast = v != 0;
        return 0;
    }
    if (level == SOL_SOCKET && opt == 16) {     /* SO_PASSCRED */
        if (len < 4)
            return -EINVAL;
        s->passcred = v != 0;
        return 0;
    }
    if (level == SOL_PACKET)
        return s->domain == AF_PACKET ? packet_setsockopt(s, opt, val, len) : -ENOPROTOOPT;
    if (level == 270 && opt == 12 && s->domain == AF_NETLINK) {
        if (len < 4)
            return -EINVAL;
        s->nl_strict = v != 0;          /* NETLINK_GET_STRICT_CHK */
        return 0;
    }
    if (level == 270 && opt == 5 && s->domain == AF_NETLINK) {
        if (len < 4)
            return -EINVAL;
        s->nl_quiet = v != 0;           /* NETLINK_NO_ENOBUFS */
        return 0;
    }
    if (level == 270 && (opt == 4 || opt == 11) && s->domain == AF_NETLINK)
        return 0;                       /* NETLINK_BROADCAST_ERROR (it changes only what the kernel's own sender
                                           is told), NETLINK_EXT_ACK (no answer has more to say) */
    if (level == 255 && opt == 1 && s->domain == AF_INET && s->type == SOCK_RAW && s->proto == IPPROTO_ICMP) {
        if (len < 4)
            return -EINVAL;
        s->icmp_filter = (uint32_t)v;   /* SOL_RAW, ICMP_FILTER */
        return 0;
    }
    return sockopt_set(s, level, opt, val, len);
}

long sys_getsockopt(long fd, int level, int opt, unsigned long val, unsigned long lenp)
{
#ifdef ARCH_OWN_ABI
    opt = arch_sockopt(level, opt);
#endif
    int err;
    struct socket *s = fd_sock(fd, &err);
    if (!s)
        return err;
    uint32_t len;
    if (get_user(len, lenp))
        return -EFAULT;
    if ((int32_t)len < 0)
        return -EINVAL;                 /* (an int: Linux's do_sock_getsockopt) */
    int wide;
    uint64_t *timeo = level == SOL_SOCKET ? timeo_opt(s, opt, &wide) : 0;
    if (timeo) {
        uint8_t b[16];
        size_t w = wide ? 8 : UWORD;
        int64_t sec = (int64_t)(*timeo / HZ), us = (int64_t)(*timeo % HZ * (1000000 / HZ));
        int32_t s4 = (int32_t)sec, u4 = (int32_t)us;
        memcpy(b, w == 8 ? (void *)&sec : (void *)&s4, w), memcpy(b + w, w == 8 ? (void *)&us : (void *)&u4, w);
        if (len > 2 * w)
            len = (uint32_t)(2 * w);
        return copy_to_user(val, b, len) || put_user(len, lenp) ? -EFAULT : 0;
    }
    if (level == 41 && s->v6 && opt == 26) {    /* IPV6_V6ONLY */
        int32_t v = s->v6only;
        uint32_t four = 4;
        if (len < 4)
            return -EINVAL;
        return copy_to_user(val, &v, 4) || put_user(four, lenp) ? -EFAULT : 0;
    }
    if (level == SOL_SOCKET && opt == SO_PEERCRED) {
        if (len < 12)
            return -EINVAL;
        if (s->domain != AF_UNIX || !s->peer_pid)
            return -ENOTCONN;
        int32_t cred[3];
        cred[0] = pid_vnr(s->peer_pid);
        cred[1] = (int32_t)s->peer_uid;
        cred[2] = (int32_t)s->peer_gid;
        if (copy_to_user(val, cred, sizeof cred))
            return -EFAULT;
        len = 12;
        return put_user(len, lenp);
    }
    if (level == SOL_SOCKET && opt == SO_PEERPIDFD) {
        /* the peer as a pidfd (as Linux 6.5+). Never "0, success" for an
           option not known here: a caller that owns the int it gets back
           (zbus) then closes its fd 0 */
        if (s->domain != AF_UNIX || !s->peer_pid)
            return -ENOTCONN;
        if (len < 4)
            return -EINVAL;
        /* (looked at before the descriptor is made; written by a copy) */
        if (!uvm_range_ok(current, val, 4))
            return -EFAULT;
        int pid = pid_vnr(s->peer_pid);
        if (pid <= 0)
            return -ESRCH;
        long pfd = pidfd_create(s->peer_pid, 0);    /* (the global pid; pid: only that the caller sees it) */
        if (pfd < 0)
            return pfd;
        int32_t v = (int32_t)pfd;
        if (put_user(v, val))
            return -EFAULT;
        len = 4;
        return put_user(len, lenp);
    }
    if (level == SOL_SOCKET && opt == 59) {     /* SO_PEERGROUPS: the peer's groups when it connected */
        if (s->domain != AF_UNIX || !s->peer_pid)
            return -ENOTCONN;
        uint32_t need = 4 * (uint32_t)s->peer_ngroups;
        if (len < need) {
            put_user(need, lenp);       /* (the room it wants, as Linux) */
            return -ERANGE;
        }
        if (need && copy_to_user(val, s->peer_groups, need))
            return -EFAULT;
        return put_user(need, lenp);
    }
    if (level == SOL_SOCKET && opt == SO_PEERSEC)
        return -ENOPROTOOPT;            /* (no security module: Linux's answer) */
    if (level == SOL_SOCKET && opt == 57) {     /* SO_COOKIE: the socket's own u64, never 0 */
        if (len < 8)
            return -EINVAL;
        if (!s->id)
            s->id = anon_ino_next();
        uint64_t c = s->id;
        if (copy_to_user(val, &c, 8))
            return -EFAULT;
        len = 8;
        return put_user(len, lenp);
    }
    if (level == 270 && opt == 9 && s->domain == AF_NETLINK) {
        /* SOL_NETLINK, NETLINK_LIST_MEMBERSHIPS: the groups' bitmap (32
           here), as much as fits; the length it needs. sd-netlink asks
           with no buffer first, for the size */
        uint32_t g = s->nl_groups;
        if (len >= 4 && put_user(g, val))
            return -EFAULT;
        len = 4;
        return put_user(len, lenp);
    }
    if (level == IPPROTO_IP && opt == 4 && s->domain == AF_INET) {
        len = 0;                        /* IP_OPTIONS: none (no IP options are kept or sent); sshd */
        return put_user(len, lenp);     /* refuses a connection whose answer is not empty */
    }
    int32_t v = 0;
    if (level == SOL_SOCKET) {
        switch (opt) {
        case SO_TYPE:  v = socktype_out(s->type); break;
        case SO_DOMAIN: v = s->v6 ? 10 : s->domain; break;
        case SO_PROTOCOL: v = s->domain == AF_UNIX ? 0 : s->proto; break;
        case SO_ACCEPTCONN: v = s->listening; break;
        case 36: v = (int32_t)s->mark; break;       /* SO_MARK */
        case 6: v = s->broadcast; break;            /* SO_BROADCAST */
        case 2: v = s->reuseaddr; break;            /* SO_REUSEADDR */
        case SO_ERROR:
            v = errno_out(s->err ? s->err : (s->type == SOCK_STREAM ? tcp_error(s) : 0));
            s->err = 0;
            break;
        case 16: v = s->passcred; break;            /* SO_PASSCRED */
        case 44: v = s->filter_locked; break;       /* SO_LOCK_FILTER */
        default: return sockopt_get(s, level, opt, val, len, lenp);
        }
    } else if (level == IPPROTO_IP && opt == 14 && s->domain == AF_INET) {
        /* IP_MTU: the path's (the interface's) for a connected socket;
           resolved sizes its EDNS0 packets by it */
        if (!s->rip)
            return -ENOTCONN;
        uint32_t hop;
        net_tx_mark = s->mark;
        net_tx_opt.oif = s->o.bindif || s->type == SOCK_STREAM ? s->o.bindif : s->o.ucif4;
        struct netdev *d = net_is_ours(s->rip) ? 0 : net_route(s->rip, &hop);
        net_tx_mark = 0;
        net_tx_opt.oif = 0;
        v = d ? route_mtu(d) : 65536;
    } else if (level == IPPROTO_IP && opt == IP_HDRINCL) {
        v = s->hdrincl || (s->type == SOCK_RAW && s->proto == 255);
    } else if (level == IPPROTO_IP && opt == 11 && s->domain == AF_INET) {
        v = s->recverr;
    } else if (level == IPPROTO_IP && opt == 10 && s->domain == AF_INET) {
        v = s->pmtudisc4;
    } else if (level == 41 && s->v6 && opt == 25) {
        v = s->recverr6;
    } else if (level == 41 && s->v6 && opt == 24) {     /* IPV6_MTU: the path's */
        if (in6_is_any(s->rip6))
            return -ENOTCONN;
        uint8_t hop[16];
        int e6, pm = ip6_pmtu(s->rip6);
        struct netdev *d = ip6_is_ours(s->rip6) || in6_eq(s->rip6, in6_loopback) ? 0 : ip6_route(s->rip6, s->type == SOCK_STREAM ? s->o.bindif : tx_if6(s, s->rip6), hop, &e6);
        v = d ? route_mtu(d) : 65536;
        v = pm && pm < v ? pm : v;
    } else if (level == 41 && s->v6 && (opt == 23 || opt == 62)) {
        v = opt == 23 ? s->pmtudisc6 : s->dontfrag6;
    } else if (level == 41 && s->v6 && opt >= 16 && opt <= 18) {   /* IPV6_UNICAST_HOPS, _MULTICAST_IF, _MULTICAST_HOPS */
        v = opt == 17 ? s->mcif6 : opt == 18 ? (s->mchops6 ? s->mchops6 : 1) : s->hlim6 ? s->hlim6 : ip6_hops(s->rip6, s->o.bindif);
    } else if (level == 270 && opt == 12 && s->domain == AF_NETLINK) {
        v = s->nl_strict;
    } else if (level == SOL_PACKET) {
        return s->domain == AF_PACKET ? packet_getsockopt(s, opt, val, lenp) : -ENOPROTOOPT;
    } else {
        return sockopt_get(s, level, opt, val, len, lenp);
    }
    if (len > 4)
        len = 4;
    return copy_to_user(val, &v, len) || put_user(len, lenp) ? -EFAULT : 0;
}

/* FIONREAD (SIOCINQ) and TIOCOUTQ (SIOCOUTQ) on a socket: what waits to
   be read (a datagram socket: the next datagram's length) and what was
   sent and is not yet taken (dbus-broker asks before each write) */
long sock_ioctl(struct socket *s, uint64_t req, unsigned long arg)
{
    int out = req == 0x5411;
    if (req != 0x541B && !out)
        return -ENOTTY;
    if (s->listening)
        return -EINVAL;                 /* (as Linux) */
    long n = 0;
    if (s->domain == AF_UNIX && s->type == SOCK_STREAM) {
        struct socket *from = out ? s->peer : s;
        n = from && from->ring ? (long)(from->rtail - from->rhead) : 0;
    } else if (s->domain == AF_INET && s->type == SOCK_STREAM) {
        n = tcp_queued(s, out);
    } else if (!out) {
        if (s->domain == AF_UNIX && s->type == SOCK_SEQPACKET)
            for (struct dgram *d = s->rq_head; d; d = d->next)
                n += d->len;            /* (all of them, as Linux's unix_inq_len) */
        else
            n = s->rq_head ? s->rq_head->len : 0;
    } else if (s->domain == AF_UNIX && s->peer) {
        for (struct dgram *d = s->peer->rq_head; d; d = d->next)
            if (d->from == s)
                n += d->len;            /* (ours, still queued at the peer) */
    }
    int32_t v = (int32_t)n;
    return put_user(v, arg);
}

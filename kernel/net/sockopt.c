/* Rainyday: the socket options that are one number each (ticket 0207): a
   table of what is taken, its range and its default; what is not in it is
   refused with ENOPROTOOPT, as by a kernel without it. The numbers live in
   struct socket's o; who does what they ask is named beside each. Options
   with more to them (addresses, groups, filters, timeouts) are socket.c's,
   looked at before this. */
#include "../errno.h"
#include "../proc.h"
#include "../uaccess.h"
#include "../lib/string.h"
#include "../cred.h"
#include "net.h"
#include "socket.h"

enum {
    A_ANY = 1,                          /* whatever the family (else: the level's) */
    A_TCP = 2,                          /* a TCP socket's only */
    A_V6 = 4,                           /* an AF_INET6 socket's only */
    A_BOOL = 8,                         /* any number: 0 or 1 */
    A_FIXED = 16,                       /* taken and not kept: read back as the default (what it is here) */
    A_NOT = 64,                         /* a bool kept the other way round (its default is 1) */
    A_BYTE = 32,                        /* a char does too (IPPROTO_IP's) */
};

#define O(f) ((uint16_t)__builtin_offsetof(struct sockopts, f))
#define NOWHERE 0xFFFF

static const struct opt {
    uint16_t level, opt, at;
    uint8_t how;
    int32_t lo, hi, def;                /* def: also what is read while it is 0, and what -1 sets where lo is -1 */
} opts[] = {
    /* SOL_SOCKET */
    { 1, 1, O(debug), A_ANY | A_BOOL, 0, 1, 0 },            /* SO_DEBUG (nothing listens to it, nor on Linux) */
    { 1, 7, NOWHERE, A_ANY | A_FIXED, 0, 0, 65536 },        /* SO_SNDBUF, a stream's SO_RCVBUF: the buffers have one size, */
    { 1, 8, NOWHERE, A_ANY | A_FIXED, 0, 0, 65536 },        /* told as it is */
    { 1, 9, O(keepalive), A_ANY | A_BOOL, 0, 1, 0 },        /* SO_KEEPALIVE (tcp.c's timer) */
    { 1, 10, O(oobinline), A_ANY | A_BOOL, 0, 1, 0 },       /* SO_OOBINLINE (a peer's urgent bytes always are; ours are refused) */
    { 1, 11, O(no_check), A_ANY | A_BOOL, 0, 1, 0 },        /* SO_NO_CHECK (a checksum is made all the same) */
    { 1, 12, O(priority), A_ANY, 0, 6, 0 },                 /* SO_PRIORITY (one queue: a hint) */
    { 1, 15, O(reuseport), A_ANY | A_BOOL, 0, 1, 0 },       /* SO_REUSEPORT (bind, listen, udp_rx, tcp.c's find) */
    { 1, 18, O(rcvlowat), A_ANY, 0, 0x7FFFFFFF, 1 },        /* SO_RCVLOWAT (tcp_recv, tcp_poll) */
    { 1, 34, O(passsec), A_ANY | A_BOOL, 0, 1, 0 },         /* SO_PASSSEC (no security module: nothing to pass) */
    { 1, 46, O(busy_poll), A_ANY, 0, 0x7FFFFFFF, 0 },       /* SO_BUSY_POLL, SO_INCOMING_CPU: hints */
    { 1, 49, O(incoming_cpu), A_ANY, -1, 0x7FFFFFFF, -1 },
    /* IPPROTO_IP */
    { 0, 1, O(tos), A_BYTE, 0, 255, 0 },                    /* IP_TOS, IP_TTL (each packet's header) */
    { 0, 2, O(ttl), A_BYTE, -1, 255, 64 },
    { 0, 7, O(retopts), A_BYTE | A_BOOL, 0, 1, 0 },         /* IP_RETOPTS (no IP options are kept: none told, as IP_OPTIONS) */
    { 0, 8, O(pktinfo), A_BYTE | A_BOOL, 0, 1, 0 },         /* IP_PKTINFO, IP_RECVTTL, IP_RECVTOS (recvmsg) */
    { 0, 12, O(recvttl), A_BYTE | A_BOOL, 0, 1, 0 },
    { 0, 13, O(recvtos), A_BYTE | A_BOOL, 0, 1, 0 },
    { 0, 15, O(freebind), A_BYTE | A_BOOL, 0, 1, 0 },       /* IP_FREEBIND (bind) */
    { 0, 33, O(mcttl), A_BYTE, -1, 255, 1 },                /* IP_MULTICAST_TTL, _LOOP, _ALL */
    { 0, 34, O(mcnoloop), A_BYTE | A_BOOL | A_NOT, 0, 1, 0 },
    { 0, 49, O(mcnotall), A_BYTE | A_BOOL | A_NOT, 0, 1, 0 },
    { 0, 24, O(late_port), A_BYTE | A_BOOL, 0, 1, 0 },      /* IP_BIND_ADDRESS_NO_PORT (bind) */
    /* IPPROTO_IPV6 */
    { 41, 19, O(mcnoloop6), A_V6 | A_BOOL | A_NOT, 0, 1, 0 },   /* IPV6_MULTICAST_LOOP */
    { 41, 49, O(pktinfo6), A_V6 | A_BOOL, 0, 1, 0 },        /* IPV6_RECVPKTINFO, _RECVHOPLIMIT, _RECVTCLASS */
    { 41, 51, O(recvhlim6), A_V6 | A_BOOL, 0, 1, 0 },
    { 41, 66, O(recvtclass6), A_V6 | A_BOOL, 0, 1, 0 },
    { 41, 67, O(tclass6), A_V6, -1, 255, 0 },               /* IPV6_TCLASS */
    { 41, 70, O(autoflow), A_V6 | A_BOOL, 0, 1, 0 },        /* IPV6_AUTOFLOWLABEL (no label is sent: a hint) */
    { 41, 72, O(addrpref), A_V6, 0, 0x7FFFFFFF, 0 },        /* IPV6_ADDR_PREFERENCES (no temporary addresses here) */
    { 41, 78, O(freebind), A_V6 | A_BOOL, 0, 1, 0 },        /* IPV6_FREEBIND */
    /* IPPROTO_TCP */
    { 6, 1, O(nodelay), A_TCP | A_BOOL, 0, 1, 0 },          /* TCP_NODELAY (output holds a small segment only while */
    { 6, 3, O(cork), A_TCP | A_BOOL, 0, 1, 0 },             /*   the window is full), TCP_CORK: hints */
    { 6, 12, NOWHERE, A_TCP | A_FIXED, 0, 0, 1 },           /* TCP_QUICKACK (tcp_quickack) */
    { 6, 2, O(maxseg), A_TCP, 0, 32767, 536 },              /* TCP_MAXSEG (parse_mss, the SYN's option) */
    { 6, 4, O(keepidle), A_TCP, 1, 32767, 7200 },           /* TCP_KEEPIDLE, _KEEPINTVL, _KEEPCNT */
    { 6, 5, O(keepintvl), A_TCP, 1, 32767, 75 },
    { 6, 6, O(keepcnt), A_TCP, 1, 127, 9 },
    { 6, 7, O(syncnt), A_TCP, 1, 127, 10 },                  /* TCP_SYNCNT */
    { 6, 9, O(defer), A_TCP, 0, 0x7FFFFFFF, 0 },            /* TCP_DEFER_ACCEPT (accept without data too: a hint) */
    { 6, 18, O(user_timeout), A_TCP, 0, 0x7FFFFFFF, 0 },    /* TCP_USER_TIMEOUT */
};

static const struct opt *look(struct socket *s, int level, int opt, long *e)
{
    *e = level != 1 && s->domain == AF_UNIX ? -EOPNOTSUPP : -ENOPROTOOPT;
    for (size_t i = 0; i < sizeof opts / sizeof *opts; i++) {
        const struct opt *o = &opts[i];
        if (o->level != level || o->opt != opt)
            continue;
        if (!(o->how & A_ANY) && s->domain != AF_INET)
            return 0;
        if (((o->how & A_TCP) && s->type != SOCK_STREAM) || ((o->how & A_V6) && !s->v6))
            return 0;
        return o;
    }
    return 0;
}

int sockopt_num(struct socket *s, int level, int opt)
{
    long e;
    const struct opt *o = look(s, level, opt, &e);
    if (!o)
        return 0;
    int32_t v = o->at == NOWHERE || (o->how & A_FIXED) ? 0 : *(int32_t *)((char *)&s->o + o->at);
    if (o->how & A_NOT)
        return !v;
    if (!v && level == 6 && opt >= 4 && opt <= 6)
        return net_nif()->keepalive[opt - 4];           /* (the namespace's sysctl) */
    return v ? v : o->def;
}

static int if_of(uint32_t addr)
{
    struct netdev *d = net_addr_dev(addr);
    return d ? d->index : (addr >> 24) == 127 ? 1 : 0;
}

static uint32_t be32(const uint8_t *b)
{
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

/* another socket of the namespace's has the group too */
static int still_joined(uint32_t g, int index)
{
    for (struct socket *s = sock_first(); s; s = s->next)
        for (int i = 0; i < 8 && s->domain == AF_INET && s->net == net_now(); i++)
            if (s->mc4[i].g == g && s->mc4[i].index == index)
                return 1;
    return 0;
}

void mc4_leave_all(struct socket *s)
{
    struct ns *was = net_ctx;
    net_ctx = s->net;
    for (int i = 0; i < 8; i++) {
        uint32_t g = s->mc4[i].g;
        s->mc4[i].g = 0;
        if (g && !still_joined(g, s->mc4[i].index))
            igmp_tell(g, s->mc4[i].index, 1);
    }
    net_ctx = was;
}

/* IP_MULTICAST_IF, IP_ADD_MEMBERSHIP, IP_DROP_MEMBERSHIP: struct in_addr
   (the first's alone), ip_mreq or ip_mreqn: the group, our address there,
   the interface's index */
static long mc4_opt(struct socket *s, int opt, uint64_t val, uint64_t len)
{
    uint8_t b[12];
    int32_t index = 0;
    uint64_t n = len >= 12 ? 12 : len >= 8 ? 8 : 4;
    memset(b, 0, sizeof b);
    if (len < (opt == 32 ? 4 : 8))
        return -EINVAL;
    if (copy_from_user(b, val, n))
        return -EFAULT;
    if (n == 12)
        memcpy(&index, b + 8, 4);
    uint32_t g = be32(b), own = n == 4 ? g : be32(b + 4);
    if (index && index != 1 && !netdev_by_index(index))
        return opt == 32 ? -EADDRNOTAVAIL : -ENODEV;
    if (!index && own && !(index = if_of(own)))
        return opt == 32 ? -EADDRNOTAVAIL : -ENODEV;
    if (opt == 32) {
        s->mcif4 = index;
        return 0;
    }
    if ((g >> 28) != 14)
        return -EINVAL;
    if (!index) {                       /* (the one its packets would leave by) */
        uint32_t hop;
        struct netdev *d = net_route(g, &hop);
        if (!d)
            return -ENODEV;
        index = d->index;
    }
    int at = -1, room = -1;
    for (int i = 0; i < 8; i++) {
        if (s->mc4[i].g == g && s->mc4[i].index == index)
            at = i;
        else if (!s->mc4[i].g && room < 0)
            room = i;
    }
    if (opt == 36) {
        if (at < 0)
            return -EADDRNOTAVAIL;
        s->mc4[at].g = 0;
        if (!still_joined(g, index))
            igmp_tell(g, index, 1);
        return 0;
    }
    if (at >= 0)
        return -EADDRINUSE;
    if (room < 0)
        return -ENOBUFS;
    int first = !still_joined(g, index);
    s->mc4[room].g = g, s->mc4[room].index = index;
    if (first)
        igmp_tell(g, index, 0);
    return 0;
}

/* its datagrams wait in a queue SO_RCVBUF gives the size of (rq_full); a stream's ring has its own */
static int queues(const struct socket *s)
{
    return s->type != SOCK_STREAM && s->domain != AF_UNIX;
}

long sockopt_set(struct socket *s, int level, int opt, uint64_t val, uint64_t len)
{
    long e;
    int32_t v;
    /* SO_LINGER: struct linger */
    if (level == 1 && opt == 13) {
        int32_t l[2];
        if (len < sizeof l)
            return -EINVAL;
        if (copy_from_user(l, val, sizeof l))
            return -EFAULT;
        s->o.linger = l[0] != 0;
        s->o.linger_s = l[1];
        return 0;
    }
    /* SO_BINDTODEVICE (a name, "": none), SO_BINDTOIFINDEX */
    if (level == 1 && (opt == 25 || opt == 62)) {
        int index = 0;
        if (opt == 62) {
            if (len < 4)
                return -EINVAL;
            if (get_user(v, val))
                return -EFAULT;
            if (v < 0 || (v && !netdev_by_index(v) && v != 1))
                return v < 0 ? -EINVAL : -ENODEV;
            index = v;
        } else {
            char n[17];
            memset(n, 0, sizeof n);
            if (copy_from_user(n, val, len < 16 ? len : 15))
                return -EFAULT;
            if (n[0]) {
                struct netdev *d = netdev_by_name(n);
                index = !strcmp(n, "lo") ? 1 : d ? d->index : 0;
                if (!index)
                    return -ENODEV;
            }
        }
        if (s->o.bindif && !capable(CAP_NET_RAW))
            return -EPERM;              /* (as Linux since 5.7: anyone may bind, not unbind) */
        if (s->domain != AF_INET)
            return 0;                   /* (nothing goes over a device from there) */
        s->o.bindif = index;
        tcp_opts_changed(s);
        return 0;
    }
    /* IP_UNICAST_IF, IPV6_UNICAST_IF: an interface's index, in network order
       both; 0: none. TCP takes it and does not look at it, as Linux */
    if ((level == 0 && opt == 50 && s->domain == AF_INET) || (level == 41 && opt == 76 && s->v6)) {
        if (len != 4)
            return -EINVAL;
        if (get_user(v, val))
            return -EFAULT;
        v = (int32_t)ntohl((uint32_t)v);
        if (v && v != 1 && !netdev_by_index(v))
            return -EADDRNOTAVAIL;
        if (v && s->o.bindif)
            return -EINVAL;             /* (bound to one already) */
        *(level ? &s->o.ucif6 : &s->o.ucif4) = v;
        return 0;
    }
    if (level == 1 && (opt == 29 || opt == 35 || opt == 63 || opt == 64)) {     /* SO_TIMESTAMP, _TIMESTAMPNS (_NEW) */
        if (len < 4)
            return -EINVAL;
        if (get_user(v, val))
            return -EFAULT;
        s->o.stamp = v ? opt : 0;
        return 0;
    }
    if (level == 1 && (opt == 32 || opt == 33) && !capable(CAP_NET_ADMIN))      /* SO_SNDBUFFORCE, SO_RCVBUFFORCE */
        return -EPERM;
    if (level == 1 && (opt == 8 || opt == 33) && queues(s)) {   /* (doubled, its most and least: as Linux's) */
        if (len < 4)
            return -EINVAL;
        if (get_user(v, val))
            return -EFAULT;
        uint32_t u = opt == 33 ? (v < 0 ? 0 : (uint32_t)v) : (uint32_t)v < RQ_BYTES ? (uint32_t)v : RQ_BYTES;
        s->rcvbuf = u > 0x3FFFFFFF ? 0x7FFFFFFE : u < 1152 ? 2304 : 2 * u;
        return 0;
    }
    if (level == 1 && (opt == 32 || opt == 33))
        return 0;
    if (level == 6 && opt == 13 && s->domain == AF_INET && s->type == SOCK_STREAM) {    /* TCP_CONGESTION: Reno */
        char n[17];
        memset(n, 0, sizeof n);
        if (copy_from_user(n, val, len < 16 ? len : 16))
            return -EFAULT;
        return strcmp(n, "reno") ? -ENOENT : 0;
    }
    if (level == 0 && s->domain == AF_INET && (opt == 32 || opt == 35 || opt == 36))
        return mc4_opt(s, opt, val, len);
    const struct opt *o = look(s, level, opt, &e);
    if (!o)
        return e;
    if (len >= 4) {
        if (get_user(v, val))
            return -EFAULT;
    } else {
        uint8_t b;
        if (!len || !(o->how & A_BYTE))
            return -EINVAL;
        if (get_user(b, val))
            return -EFAULT;
        v = b;
    }
    if (level == 6 && opt == 12)
        tcp_quickack(s, v != 0);
    if (o->how & A_FIXED)
        return 0;
    if (o->how & A_BOOL)
        v = o->how & A_NOT ? !v : v != 0;
    if (opt == 12 && level == 1 && (v < 0 || v > 6))
        return capable(CAP_NET_ADMIN) ? 0 : -EPERM;
    if (v < o->lo || v > o->hi || (level == 0 && opt == 2 && v == 0) || (level == 6 && opt == 2 && v && v < 88))
        return -EINVAL;
    *(int32_t *)((char *)&s->o + o->at) = o->lo == -1 && v == -1 ? 0 : v;
    if (s->domain == AF_INET && s->type == SOCK_STREAM)
        tcp_opts_changed(s);
    return 0;
}

long sockopt_get(struct socket *s, int level, int opt, uint64_t val, uint32_t len, uint64_t lenp)
{
    int32_t v[2];
    uint32_t n = 4;
    long e;
    if (level == 1 && opt == 13) {
        v[0] = s->o.linger, v[1] = s->o.linger_s, n = 8;
    } else if (level == 0 && opt == 32 && s->domain == AF_INET) {   /* IP_MULTICAST_IF: our address there */
        struct netdev *d = netdev_by_index(s->mcif4);
        uint32_t a = s->mcif4 == 1 ? 0x7F000001 : d ? d->ip : 0;
        v[0] = (int32_t)htonl(a);
    } else if ((level == 0 && opt == 50 && s->domain == AF_INET) || (level == 41 && opt == 76 && s->v6)) {
        v[0] = (int32_t)htonl((uint32_t)(level ? s->o.ucif6 : s->o.ucif4));
    } else if (level == 1 && opt == 8 && queues(s)) {
        v[0] = (int32_t)(s->rcvbuf ? s->rcvbuf : RQ_BYTES);
    } else if (level == 1 && opt == 62) {
        v[0] = s->o.bindif;
    } else if ((level == 1 && opt == 25) || (level == 6 && opt == 13 && s->domain == AF_INET && s->type == SOCK_STREAM)) {
        char name[17];                  /* SO_BINDTODEVICE, TCP_CONGESTION: a name */
        memset(name, 0, sizeof name);
        struct netdev *d = opt == 25 && s->o.bindif ? netdev_by_index(s->o.bindif) : 0;
        const char *w = opt == 13 ? "reno" : s->o.bindif == 1 ? "lo" : d ? d->name : "";
        for (int i = 0; i < 15 && w[i]; i++)
            name[i] = w[i];
        n = opt == 13 ? 16 : name[0] ? (uint32_t)strlen(name) + 1 : 0;
        if (opt == 25 && len < n)
            return -EINVAL;
        n = n < len ? n : len;
        return copy_to_user(val, name, n) || put_user(n, lenp) ? -EFAULT : 0;
    } else if (level == 1 && (opt == 29 || opt == 35 || opt == 63 || opt == 64)) {
        v[0] = s->o.stamp == opt;
    } else if (level == 6 && opt == 11 && s->domain == AF_INET && s->type == SOCK_STREAM) {        /* TCP_INFO */
        uint64_t i[TCP_INFO_SIZE / 8];
        tcp_info(s, i);
        n = len < sizeof i ? len : (uint32_t)sizeof i;
        return copy_to_user(val, i, n) || put_user(n, lenp) ? -EFAULT : 0;
    } else {
        const struct opt *o = look(s, level, opt, &e);
        if (!o && s->domain == AF_INET && !s->v6 && level != 0 && level != 1 && !(level == 6 && s->type == SOCK_STREAM))
            return -EOPNOTSUPP;         /* (a level it has not: as Linux's IPv4, set is ENOPROTOOPT) */
        if (!o)
            return e;
        v[0] = sockopt_num(s, level, opt);
        if (level == 6 && opt == 2)
            v[0] = tcp_mss_now(s, v[0]);
        if ((o->how & A_BYTE) && len && len < 4 && v[0] >= 0 && v[0] < 256) {
            uint8_t b = (uint8_t)v[0];  /* (asked with a char: answered with one, as Linux) */
            n = 1;
            return put_user(b, val) || put_user(n, lenp) ? -EFAULT : 0;
        }
    }
    if (n > len)
        n = len;
    return copy_to_user(val, v, n) || put_user(n, lenp) ? -EFAULT : 0;
}

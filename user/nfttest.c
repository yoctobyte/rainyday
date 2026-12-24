/* Rainyday: nftables (NETLINK_NETFILTER, the unit NFTABLES), raw
   netlink, as nft(8) speaks it. A table, an input and an output chain,
   rules matching UDP ports (payload, cmp, meta l4proto, counter,
   immediate): what they drop is dropped, over lo (input: never
   arrives; output: sendto's EPERM), what they do not is not. The ruleset
   dumped back, a counter counted. A batch with what the filter does not
   do (a lookup) refused whole: a chain added before it in that batch is
   not there. A jump loop: ELOOP. A policy drop with one port accepted.
   The table deleted: everything passes again. Without CAP_NET_ADMIN:
   EPERM. NAT and forwarding between two TUN interfaces (0166):
   ip_forward, TTL, masquerade (ports kept, a clash moved), its answers,
   a related ICMP error, an echo, dnat, a libvirt-like forward filter;
   10000 short connections over lo to a port with a dnat for outsiders;
   NAT where it cannot run refused. Runs on Linux the same (as root,
   nf_tables loaded).
   Prints "nfttest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <linux/netlink.h>
#include <linux/netfilter.h>
#include <linux/netfilter/nfnetlink.h>
#include <linux/netfilter/nf_tables.h>
#include <linux/netfilter/nf_conntrack_common.h>
#include <linux/netfilter/nf_tables_compat.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("nfttest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

/* ---- building messages ---- */

static char buf[16384];
static size_t len;
static uint32_t seq = 100;
static size_t msg_at;

static void begin(uint16_t type, uint16_t flags, int family)
{
    msg_at = len;
    struct nlmsghdr *h = (struct nlmsghdr *)(buf + len);
    memset(h, 0, NLMSG_HDRLEN + 4);
    h->nlmsg_type = type;
    h->nlmsg_flags = NLM_F_REQUEST | flags;
    h->nlmsg_seq = ++seq;
    struct nfgenmsg *g = NLMSG_DATA(h);
    g->nfgen_family = (uint8_t)family;
    g->version = NFNETLINK_V0;
    g->res_id = htons(type == NFNL_MSG_BATCH_BEGIN || type == NFNL_MSG_BATCH_END ? NFNL_SUBSYS_NFTABLES : 0);
    len += NLMSG_HDRLEN + 4;
}

static void end(void)
{
    ((struct nlmsghdr *)(buf + msg_at))->nlmsg_len = (uint32_t)(len - msg_at);
    len = NLMSG_ALIGN(len);
}

static void attr(uint16_t type, const void *d, size_t n)
{
    struct nlattr *a = (struct nlattr *)(buf + len);
    a->nla_type = type;
    a->nla_len = (uint16_t)(NLA_HDRLEN + n);
    memcpy(buf + len + NLA_HDRLEN, d, n);
    memset(buf + len + NLA_HDRLEN + n, 0, NLA_ALIGN(n) - n);
    len += NLA_HDRLEN + NLA_ALIGN(n);
}

static void a32(uint16_t type, uint32_t v) { v = htonl(v); attr(type, &v, 4); }
static void astr(uint16_t type, const char *s) { attr(type, s, strlen(s) + 1); }
static size_t nest(uint16_t type) { size_t at = len; attr(type | NLA_F_NESTED, 0, 0); return at; }
static void nest_end(size_t at) { ((struct nlattr *)(buf + at))->nla_len = (uint16_t)(len - at); }

static void value(uint16_t type, const void *d, size_t n)
{
    size_t a = nest(type);
    attr(NFTA_DATA_VALUE, d, n);
    nest_end(a);
}

static size_t expr(const char *name)
{
    size_t el = nest(NFTA_LIST_ELEM);
    astr(NFTA_EXPR_NAME, name);
    return el;
}

static void e_payload(int base, int off, int n)
{
    size_t el = expr("payload"), d = nest(NFTA_EXPR_DATA);
    a32(NFTA_PAYLOAD_DREG, NFT_REG_1);
    a32(NFTA_PAYLOAD_BASE, (uint32_t)base);
    a32(NFTA_PAYLOAD_OFFSET, (uint32_t)off);
    a32(NFTA_PAYLOAD_LEN, (uint32_t)n);
    nest_end(d);
    nest_end(el);
}

static void e_meta(int key)
{
    size_t el = expr("meta"), d = nest(NFTA_EXPR_DATA);
    a32(NFTA_META_DREG, NFT_REG_1);
    a32(NFTA_META_KEY, (uint32_t)key);
    nest_end(d);
    nest_end(el);
}

static void e_cmp(const void *v, size_t n)
{
    size_t el = expr("cmp"), d = nest(NFTA_EXPR_DATA);
    a32(NFTA_CMP_SREG, NFT_REG_1);
    a32(NFTA_CMP_OP, NFT_CMP_EQ);
    value(NFTA_CMP_DATA, v, n);
    nest_end(d);
    nest_end(el);
}

static void e_cmp_op(int op, const void *v, size_t n)
{
    size_t el = expr("cmp"), d = nest(NFTA_EXPR_DATA);
    a32(NFTA_CMP_SREG, NFT_REG_1);
    a32(NFTA_CMP_OP, (uint32_t)op);
    value(NFTA_CMP_DATA, v, n);
    nest_end(d);
    nest_end(el);
}

/* ct state & mask != 0, as nft compiles "ct state established,related" */
static void e_ct_state(uint32_t mask)
{
    size_t el = expr("ct"), d = nest(NFTA_EXPR_DATA);
    a32(NFTA_CT_DREG, NFT_REG_1);
    a32(NFTA_CT_KEY, NFT_CT_STATE);
    nest_end(d);
    nest_end(el);
    el = expr("bitwise");
    d = nest(NFTA_EXPR_DATA);
    a32(NFTA_BITWISE_SREG, NFT_REG_1);
    a32(NFTA_BITWISE_DREG, NFT_REG_1);
    a32(NFTA_BITWISE_LEN, 4);
    uint32_t zero = 0;
    value(NFTA_BITWISE_MASK, &mask, 4);
    value(NFTA_BITWISE_XOR, &zero, 4);
    nest_end(d);
    nest_end(el);
    e_cmp_op(NFT_CMP_NEQ, &zero, 4);
}

static void e_counter(void)
{
    size_t el = expr("counter"), d = nest(NFTA_EXPR_DATA);
    uint64_t z = 0;
    attr(NFTA_COUNTER_BYTES, &z, 8);
    attr(NFTA_COUNTER_PACKETS, &z, 8);
    nest_end(d);
    nest_end(el);
}

static void e_verdict(int code, const char *chain)
{
    size_t el = expr("immediate"), d = nest(NFTA_EXPR_DATA);
    a32(NFTA_IMMEDIATE_DREG, NFT_REG_VERDICT);
    size_t dd = nest(NFTA_IMMEDIATE_DATA), v = nest(NFTA_DATA_VERDICT);
    a32(NFTA_VERDICT_CODE, (uint32_t)code);
    if (chain)
        astr(NFTA_VERDICT_CHAIN, chain);
    nest_end(v);
    nest_end(dd);
    nest_end(d);
    nest_end(el);
}

static int fam = NFPROTO_INET;          /* the tables' family (the NAT part: NFPROTO_IPV4) */
static void rule_begin(const char *t, const char *c);
static void rule_end(void);

/* a set of ports (2-byte keys) */
static void m_set(const char *t, const char *name, uint32_t flags, uint32_t id)
{
    begin(NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_NEWSET, NLM_F_ACK | NLM_F_CREATE, NFPROTO_INET);
    astr(NFTA_SET_TABLE, t);
    astr(NFTA_SET_NAME, name);
    a32(NFTA_SET_FLAGS, flags);
    a32(NFTA_SET_KEY_TYPE, 13);         /* (nft's inet_service) */
    a32(NFTA_SET_KEY_LEN, 2);
    a32(NFTA_SET_ID, id);
    end();
}

/* elements: ports, each with its flags */
static void m_elems(int type, const char *t, const char *set, uint32_t id, const int *ports, const int *fl, int n)
{
    begin(NFNL_SUBSYS_NFTABLES << 8 | type, NLM_F_ACK | NLM_F_CREATE, NFPROTO_INET);
    astr(NFTA_SET_ELEM_LIST_TABLE, t);
    if (set)
        astr(NFTA_SET_ELEM_LIST_SET, set);
    if (id)
        a32(NFTA_SET_ELEM_LIST_SET_ID, id);
    size_t l = nest(NFTA_SET_ELEM_LIST_ELEMENTS);
    for (int i = 0; i < n; i++) {
        size_t el = nest(NFTA_LIST_ELEM);
        uint16_t k = htons((uint16_t)ports[i]);
        value(NFTA_SET_ELEM_KEY, &k, 2);
        if (fl && fl[i])
            a32(NFTA_SET_ELEM_FLAGS, (uint32_t)fl[i]);
        nest_end(el);
    }
    nest_end(l);
    end();
}

/* udp dport [!=] @set drop: the set by name or by its id */
static void lookup_rule(const char *t, const char *c, const char *set, uint32_t id, int inv)
{
    rule_begin(t, c);
    uint8_t udp = IPPROTO_UDP;
    e_meta(NFT_META_L4PROTO);
    e_cmp(&udp, 1);
    e_payload(NFT_PAYLOAD_TRANSPORT_HEADER, 2, 2);
    size_t el = expr("lookup"), d = nest(NFTA_EXPR_DATA);
    astr(NFTA_LOOKUP_SET, set);
    if (id)
        a32(NFTA_LOOKUP_SET_ID, id);
    a32(NFTA_LOOKUP_SREG, NFT_REG_1);
    if (inv)
        a32(NFTA_LOOKUP_FLAGS, NFT_LOOKUP_F_INV);
    nest_end(d);
    nest_end(el);
    e_verdict(NF_DROP, 0);
    rule_end();
}

/* proto dport P reject (type, code) */
static void reject_rule(const char *t, const char *c, int proto, int port, int type, int code)
{
    rule_begin(t, c);
    uint8_t pr = (uint8_t)proto;
    e_meta(NFT_META_L4PROTO);
    e_cmp(&pr, 1);
    e_payload(NFT_PAYLOAD_TRANSPORT_HEADER, 2, 2);
    uint16_t p = htons((uint16_t)port);
    e_cmp(&p, 2);
    size_t el = expr("reject"), d = nest(NFTA_EXPR_DATA);
    a32(NFTA_REJECT_TYPE, (uint32_t)type);
    uint8_t cd = (uint8_t)code;
    attr(NFTA_REJECT_ICMP_CODE, &cd, 1);
    nest_end(d);
    nest_end(el);
    rule_end();
}

static void batch_begin(void) { begin(NFNL_MSG_BATCH_BEGIN, 0, 0); end(); }
static void batch_end(void) { begin(NFNL_MSG_BATCH_END, 0, 0); end(); }

static void m_table(int type, const char *name)
{
    begin(NFNL_SUBSYS_NFTABLES << 8 | type, NLM_F_ACK | (type == NFT_MSG_NEWTABLE ? NLM_F_CREATE : 0), fam);
    astr(NFTA_TABLE_NAME, name);
    end();
}

static const char *chain_type = "filter";
static int chain_prio;
static void m_chain(const char *t, const char *c, int hook, int policy)
{
    begin(NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_NEWCHAIN, NLM_F_ACK | NLM_F_CREATE, fam);
    astr(NFTA_CHAIN_TABLE, t);
    astr(NFTA_CHAIN_NAME, c);
    if (hook >= 0) {
        size_t h = nest(NFTA_CHAIN_HOOK);
        a32(NFTA_HOOK_HOOKNUM, (uint32_t)hook);
        a32(NFTA_HOOK_PRIORITY, (uint32_t)chain_prio);
        nest_end(h);
        a32(NFTA_CHAIN_POLICY, (uint32_t)policy);
        astr(NFTA_CHAIN_TYPE, chain_type);
    }
    end();
}

static size_t rule_exprs;
static void rule_begin(const char *t, const char *c)
{
    begin(NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_NEWRULE, NLM_F_ACK | NLM_F_CREATE | NLM_F_APPEND, fam);
    astr(NFTA_RULE_TABLE, t);
    astr(NFTA_RULE_CHAIN, c);
    rule_exprs = nest(NFTA_RULE_EXPRESSIONS);
}
static void rule_end(void) { nest_end(rule_exprs); end(); }

/* udp dport P <verdict> */
static void udp_port_rule(const char *t, const char *c, int port, int verdict, int counter)
{
    rule_begin(t, c);
    uint8_t udp = IPPROTO_UDP;
    e_meta(NFT_META_L4PROTO);
    e_cmp(&udp, 1);
    e_payload(NFT_PAYLOAD_TRANSPORT_HEADER, 2, 2);
    uint16_t p = htons((uint16_t)port);
    e_cmp(&p, 2);
    if (counter)
        e_counter();
    e_verdict(verdict, 0);
    rule_end();
}

/* ---- talking ---- */

static int fd;
static char rbuf[65536];

/* send what is built; every answer read: the first error among them (0: none) */
static int talk(void)
{
    uint32_t first = 0, last = seq;
    for (size_t at = 0; at < len;) {
        struct nlmsghdr *h = (struct nlmsghdr *)(buf + at);
        if (!first)
            first = h->nlmsg_seq;
        at += NLMSG_ALIGN(h->nlmsg_len);
    }
    if (send(fd, buf, len, 0) != (ssize_t)len) {
        len = 0;
        return -1000;
    }
    len = 0;
    int err = 0;
    struct pollfd p = { fd, POLLIN, 0 };
    while (poll(&p, 1, 300) > 0) {
        ssize_t r = recv(fd, rbuf, sizeof rbuf, 0);
        if (r <= 0)
            break;
        for (struct nlmsghdr *h = (struct nlmsghdr *)rbuf; NLMSG_OK(h, r); h = NLMSG_NEXT(h, r))
            if (h->nlmsg_type == NLMSG_ERROR && h->nlmsg_seq >= first && h->nlmsg_seq <= last) {
                int e = ((struct nlmsgerr *)NLMSG_DATA(h))->error;
                if (e && !err)
                    err = e;
            }
    }
    return err;
}

/* a dump: how many messages of type came back, and the text of their attributes */
static char seen[65536];
static size_t seen_len;
static int dump(int type)
{
    begin(NFNL_SUBSYS_NFTABLES << 8 | type, NLM_F_DUMP, NFPROTO_UNSPEC);
    end();
    if (send(fd, buf, len, 0) != (ssize_t)len)
        return -1;
    len = 0;
    int n = 0, over = 0;
    seen_len = 0;
    while (!over) {
        ssize_t r = recv(fd, rbuf, sizeof rbuf, 0);
        if (r <= 0)
            return -1;
        for (struct nlmsghdr *h = (struct nlmsghdr *)rbuf; NLMSG_OK(h, r); h = NLMSG_NEXT(h, r)) {
            if (h->nlmsg_type == NLMSG_DONE || h->nlmsg_type == NLMSG_ERROR) {
                over = 1;
                break;
            }
            if ((h->nlmsg_type & 0xFF) == (type == NFT_MSG_GETTABLE ? NFT_MSG_NEWTABLE :
                                           type == NFT_MSG_GETCHAIN ? NFT_MSG_NEWCHAIN : NFT_MSG_NEWRULE)) {
                n++;
                size_t k = h->nlmsg_len;
                if (seen_len + k < sizeof seen) {
                    memcpy(seen + seen_len, h, k);
                    seen_len += k;
                }
            }
        }
    }
    return n;
}

static int seen_has(const void *d, size_t n)
{
    return memmem(seen, seen_len, d, n) != 0;
}

/* the counter's packets in what a rule dump saw: the first counter's */
static uint64_t first_counter(void)
{
    static const char name[] = "counter";
    char *p = memmem(seen, seen_len, name, sizeof name);
    if (!p)
        return (uint64_t)-1;
    /* then EXPR_DATA { BYTES be64, PACKETS be64 } */
    p += 8;                             /* "counter\0" */
    p += 4;                             /* EXPR_DATA's header */
    p += 4 + 8;                         /* BYTES */
    p += 4;                             /* PACKETS' header */
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
        v = v << 8 | (uint8_t)p[i];
    return v;
}

/* ---- traffic over lo ---- */

static int udp_bound(int port)
{
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0) {
        close(s);
        return -1;
    }
    return s;
}

/* 1: a datagram to port arrives; 0: it does not; -errno: sendto failed */
static int reaches(int port)
{
    int r = udp_bound(port);
    if (r < 0)
        return -1000;
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int out;
    if (sendto(s, "x", 1, 0, (struct sockaddr *)&a, sizeof a) < 0) {
        out = -errno;
    } else {
        struct pollfd p = { r, POLLIN, 0 };
        out = poll(&p, 1, 300) > 0;
    }
    close(s);
    close(r);
    return out;
}

static void lo_up(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "lo");
    if (ioctl(s, SIOCGIFFLAGS, &r) == 0 && !(r.ifr_flags & IFF_UP)) {
        r.ifr_flags |= IFF_UP;
        ioctl(s, SIOCSIFFLAGS, &r);
    }
    close(s);
}

/* ---- NAT and forwarding (0166), between two TUN interfaces: natin
   192.168.77.1/24 (a guest network), natout 10.78.0.1/24 (the world) ---- */

static int tun_open(const char *name, uint32_t addr)
{
    int t = open("/dev/net/tun", O_RDWR | O_NONBLOCK);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strncpy(r.ifr_name, name, IFNAMSIZ - 1);
    r.ifr_flags = 0x0001 | 0x1000;      /* IFF_TUN, IFF_NO_PI */
    if (t < 0 || ioctl(t, _IOW('T', 202, int) /* TUNSETIFF */, &r) < 0)
        return -1;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in *a = (struct sockaddr_in *)&r.ifr_addr;
    a->sin_family = AF_INET;
    a->sin_addr.s_addr = htonl(addr);
    if (ioctl(s, SIOCSIFADDR, &r) < 0)
        return -1;
    a->sin_addr.s_addr = htonl(0xffffff00);
    if (ioctl(s, SIOCSIFNETMASK, &r) < 0 || ioctl(s, SIOCGIFFLAGS, &r) < 0)
        return -1;
    r.ifr_flags |= IFF_UP;
    if (ioctl(s, SIOCSIFFLAGS, &r) < 0)
        return -1;
    close(s);
    return t;
}

static uint32_t sum16(const uint8_t *p, size_t n, uint32_t s)
{
    for (size_t i = 0; i + 1 < n; i += 2)
        s += (uint32_t)(p[i] << 8 | p[i + 1]);
    if (n & 1)
        s += (uint32_t)p[n - 1] << 8;
    return s;
}
static uint16_t fold(uint32_t s)
{
    while (s >> 16)
        s = (s & 0xffff) + (s >> 16);
    return (uint16_t)~s;
}

/* an IPv4 packet: header, then l4 (n bytes); its checksums made */
static size_t mk4(uint8_t *p, uint8_t proto, uint8_t ttl, uint32_t src, uint32_t dst, const uint8_t *l4, size_t n)
{
    memset(p, 0, 20);
    p[0] = 0x45;
    p[2] = (uint8_t)((20 + n) >> 8), p[3] = (uint8_t)(20 + n);
    p[6] = 0x40;
    p[8] = ttl;
    p[9] = proto;
    uint32_t s = htonl(src), d = htonl(dst);
    memcpy(p + 12, &s, 4);
    memcpy(p + 16, &d, 4);
    uint16_t c = htons(fold(sum16(p, 20, 0)));
    memcpy(p + 10, &c, 2);
    memcpy(p + 20, l4, n);
    if (proto == IPPROTO_UDP || proto == IPPROTO_TCP) {
        size_t at = proto == IPPROTO_UDP ? 6 : 16;
        p[20 + at] = p[21 + at] = 0;
        uint32_t ps = sum16(p + 12, 8, 0) + proto + (uint32_t)n;
        c = htons(fold(sum16(p + 20, n, ps)));
        memcpy(p + 20 + at, &c, 2);
    } else if (proto == IPPROTO_ICMP) {
        p[22] = p[23] = 0;
        c = htons(fold(sum16(p + 20, n, 0)));
        memcpy(p + 22, &c, 2);
    }
    return 20 + n;
}

static size_t udp4(uint8_t *p, uint32_t src, int sp, uint32_t dst, int dp, uint8_t ttl)
{
    uint8_t u[12] = { (uint8_t)(sp >> 8), (uint8_t)sp, (uint8_t)(dp >> 8), (uint8_t)dp, 0, 12, 0, 0, 'n', 'a', 't', '!' };
    return mk4(p, IPPROTO_UDP, ttl, src, dst, u, sizeof u);
}

/* the packet's checksums hold (IP header; UDP's, TCP's or ICMP's) */
static int sums_ok(const uint8_t *p, size_t n)
{
    if (n < 20 || fold(sum16(p, 20, 0)) != 0)
        return 0;
    size_t l = n - 20;
    if (p[9] == IPPROTO_UDP || p[9] == IPPROTO_TCP)
        return fold(sum16(p + 20, l, sum16(p + 12, 8, 0) + p[9] + (uint32_t)l)) == 0;
    if (p[9] == IPPROTO_ICMP)
        return fold(sum16(p + 20, l, 0)) == 0;
    return 1;
}

static uint32_t a4(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return ntohl(v); }
static int p16(const uint8_t *p) { return p[0] << 8 | p[1]; }

/* the next IPv4 packet of proto out of a TUN (others, IPv6's, passed over): its length, 0: none in 200 ms */
static uint8_t got[2048];
static size_t next4(int t, uint8_t proto)
{
    for (int k = 0; k < 20; k++) {
        struct pollfd pf = { t, POLLIN, 0 };
        if (poll(&pf, 1, 200) <= 0)
            return 0;
        ssize_t r = read(t, got, sizeof got);
        if (r >= 20 && (got[0] >> 4) == 4 && got[9] == proto)
            return (size_t)r;
    }
    return 0;
}
static void put(int t, const uint8_t *p, size_t n)
{
    if (write(t, p, n) != (ssize_t)n)
        check("a packet written to a TUN", 0);
}
static void drain(int t) { while (read(t, got, sizeof got) > 0); }

static void e_imm(int reg, const void *d, size_t n)
{
    size_t el = expr("immediate"), x = nest(NFTA_EXPR_DATA);
    a32(NFTA_IMMEDIATE_DREG, (uint32_t)reg);
    value(NFTA_IMMEDIATE_DATA, d, n);
    nest_end(x);
    nest_end(el);
}

static int sysctl_w(const char *path, const char *v)
{
    int f = open(path, O_WRONLY);
    if (f < 0)
        return -1;
    ssize_t r = write(f, v, strlen(v));
    close(f);
    return r == (ssize_t)strlen(v) ? 0 : -1;
}

#define IN_GW  0xC0A84D01u              /* 192.168.77.1 */
#define GUEST  0xC0A84D02u              /* 192.168.77.2 */
#define GUEST2 0xC0A84D03u
#define OUT_GW 0x0A4E0001u              /* 10.78.0.1 */
#define REMOTE 0x0A4E0002u              /* 10.78.0.2 */

static void many_over_lo(int count)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(7070), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    check("a listener on 7070", bind(l, (struct sockaddr *)&a, sizeof a) == 0 && listen(l, 16) == 0);
    for (int i = 0; i < count; i++) {
        int c = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
        int r = connect(c, (struct sockaddr *)&a, sizeof a);
        struct pollfd pf = { l, POLLIN, 0 };
        int up = (r == 0 || errno == EINPROGRESS) && poll(&pf, 1, 700) == 1;
        int s = up ? accept(l, 0, 0) : -1;
        close(c);
        if (s >= 0)
            close(s);
        else {
            printf("nfttest: connection %d over lo not there\n", i);
            check("many short connections over lo to a dnat's port", 0);
            break;
        }
    }
    close(l);
}

static void nat_part(void)
{
    int ti = tun_open("natin", IN_GW), to = tun_open("natout", OUT_GW);
    check("two TUN interfaces up", ti >= 0 && to >= 0);
    if (ti < 0 || to < 0)
        return;
    uint8_t p[256];
    size_t n;
    usleep(100000);
    drain(ti), drain(to);
    check("ip_forward 0 taken", sysctl_w("/proc/sys/net/ipv4/ip_forward", "0") == 0);
    n = udp4(p, GUEST, 4000, REMOTE, 53, 64);
    put(ti, p, n);
    check("forwarding off: nothing routed", next4(to, IPPROTO_UDP) == 0);
    check("ip_forward 1 taken", sysctl_w("/proc/sys/net/ipv4/ip_forward", "1") == 0);
    char v[8] = { 0 };
    int f = open("/proc/sys/net/ipv4/ip_forward", O_RDONLY);
    check("ip_forward reads 1", f >= 0 && read(f, v, sizeof v - 1) > 0 && v[0] == '1');
    close(f);
    put(ti, p, n);
    size_t m = next4(to, IPPROTO_UDP);
    check("forwarded: out of natout, the TTL one less, the source kept",
          m == n && got[8] == 63 && a4(got + 12) == GUEST && a4(got + 16) == REMOTE && sums_ok(got, m));
    n = udp4(p, GUEST, 4000, REMOTE, 53, 1);
    put(ti, p, n);
    m = next4(ti, IPPROTO_ICMP);
    check("TTL 1: time exceeded, from the router's address", m && got[20] == 11 && a4(got + 12) == IN_GW &&
          a4(got + 16) == GUEST && sums_ok(got, m));
    n = udp4(p, GUEST, 4000, 0x0B000001u, 53, 64);
    put(ti, p, n);
    m = next4(ti, IPPROTO_ICMP);
    (void)m;    /* (no route to 11/8: a default route may be there, through eth0; not asked) */

    /* masquerade out of natout, dnat 10.78.0.1:5353 -> 192.168.77.2:53, a forward filter as libvirt's */
    int oi = (int)if_nametoindex("natout"), ii = (int)if_nametoindex("natin");
    fam = NFPROTO_IPV4;
    chain_type = "nat";
    batch_begin();
    m_table(NFT_MSG_NEWTABLE, "nat4");
    m_chain("nat4", "post", NF_INET_POST_ROUTING, NF_ACCEPT);
    m_chain("nat4", "pre", NF_INET_PRE_ROUTING, NF_ACCEPT);
    rule_begin("nat4", "post");
    e_meta(NFT_META_OIF);
    e_cmp(&oi, 4);
    nest_end(expr("masq"));
    rule_end();
    rule_begin("nat4", "pre");
    uint8_t udp = IPPROTO_UDP;
    e_meta(NFT_META_L4PROTO);
    e_cmp(&udp, 1);
    e_payload(NFT_PAYLOAD_TRANSPORT_HEADER, 2, 2);
    uint16_t dp = htons(5353);
    e_cmp(&dp, 2);
    uint32_t to_a = htonl(GUEST);
    uint16_t to_p = htons(53);
    e_imm(NFT_REG_1, &to_a, 4);
    e_imm(NFT_REG_2, &to_p, 2);
    size_t el = expr("nat"), d = nest(NFTA_EXPR_DATA);
    a32(NFTA_NAT_TYPE, NFT_NAT_DNAT);
    a32(NFTA_NAT_FAMILY, NFPROTO_IPV4);
    a32(NFTA_NAT_REG_ADDR_MIN, NFT_REG_1);
    a32(NFTA_NAT_REG_PROTO_MIN, NFT_REG_2);
    nest_end(d);
    nest_end(el);
    rule_end();
    chain_type = "filter";
    m_chain("nat4", "fwd", NF_INET_FORWARD, NF_ACCEPT);
    rule_begin("nat4", "fwd");
    e_ct_state(NF_CT_STATE_BIT(IP_CT_ESTABLISHED) | NF_CT_STATE_BIT(IP_CT_RELATED));
    e_verdict(NF_ACCEPT, 0);
    rule_end();
    rule_begin("nat4", "fwd");          /* from natout, new: only to the dnat's 53 */
    e_meta(NFT_META_IIF);
    e_cmp(&oi, 4);
    e_meta(NFT_META_L4PROTO);
    e_cmp(&udp, 1);
    e_payload(NFT_PAYLOAD_TRANSPORT_HEADER, 2, 2);
    uint16_t p53 = htons(53);
    e_cmp_op(NFT_CMP_NEQ, &p53, 2);
    e_verdict(NF_DROP, 0);
    rule_end();
    batch_end();
    int te = talk();
    if (te)
        printf("nfttest: the NAT batch: %d\n", te);
    check("masquerade, dnat, a forward filter taken", te == 0);

    n = udp4(p, GUEST, 4000, REMOTE, 53, 64);
    put(ti, p, n);
    m = next4(to, IPPROTO_UDP);
    check("masqueraded: the source natout's address, the port kept, checksums right",
          m == n && a4(got + 12) == OUT_GW && p16(got + 20) == 4000 && a4(got + 16) == REMOTE && sums_ok(got, m));
    n = udp4(p, REMOTE, 53, OUT_GW, 4000, 64);
    put(to, p, n);
    m = next4(ti, IPPROTO_UDP);
    check("its answer: back to 192.168.77.2:4000 (established through the filter)",
          m == n && a4(got + 16) == GUEST && p16(got + 22) == 4000 && a4(got + 12) == REMOTE && sums_ok(got, m));
    n = udp4(p, GUEST2, 4000, REMOTE, 53, 64);
    put(ti, p, n);
    m = next4(to, IPPROTO_UDP);
    int port2 = m ? p16(got + 20) : -1;
    check("a second guest from the same port: another port", m == n && a4(got + 12) == OUT_GW && port2 != 4000 &&
          port2 >= 1024 && sums_ok(got, m));
    n = udp4(p, REMOTE, 53, OUT_GW, port2, 64);
    put(to, p, n);
    m = next4(ti, IPPROTO_UDP);
    check("its answer to the second guest", m && a4(got + 16) == GUEST2 && p16(got + 22) == 4000 && sums_ok(got, m));

    /* an ICMP error about the first: port unreachable from the remote, quoting what it got */
    {
        uint8_t q[20 + 8], e[8 + sizeof q];
        n = udp4(p, OUT_GW, 4000, REMOTE, 53, 63);
        memcpy(q, p, sizeof q);
        memset(e, 0, 8);
        e[0] = 3, e[1] = 3;
        memcpy(e + 8, q, sizeof q);
        n = mk4(p, IPPROTO_ICMP, 64, REMOTE, OUT_GW, e, sizeof e);
        put(to, p, n);
        m = next4(ti, IPPROTO_ICMP);
        check("an ICMP error, related: to the guest, its quoted packet the guest's own",
              m == n && a4(got + 16) == GUEST && got[20] == 3 && a4(got + 28 + 12) == GUEST && p16(got + 48) == 4000 &&
                  fold(sum16(got + 28, 20, 0)) == 0 && sums_ok(got, m));
    }
    /* ping through: the identifier kept */
    {
        uint8_t e[16] = { 8, 0, 0, 0, 0x12, 0x34, 0, 1, 'p', 'i', 'n', 'g' };
        n = mk4(p, IPPROTO_ICMP, 64, GUEST, REMOTE, e, sizeof e);
        put(ti, p, n);
        m = next4(to, IPPROTO_ICMP);
        check("an echo masqueraded", m == n && a4(got + 12) == OUT_GW && got[20] == 8 && sums_ok(got, m));
        int id = m ? p16(got + 24) : 0;
        e[0] = 0;
        e[4] = (uint8_t)(id >> 8), e[5] = (uint8_t)id;
        n = mk4(p, IPPROTO_ICMP, 64, REMOTE, OUT_GW, e, sizeof e);
        put(to, p, n);
        m = next4(ti, IPPROTO_ICMP);
        check("its reply back to the guest, the identifier its own", m == n && a4(got + 16) == GUEST && got[20] == 0 &&
              p16(got + 24) == 0x1234 && sums_ok(got, m));
    }
    /* dnat: 10.78.0.1:5353 from outside to 192.168.77.2:53, and the answer back */
    n = udp4(p, REMOTE, 7000, OUT_GW, 5353, 64);
    put(to, p, n);
    m = next4(ti, IPPROTO_UDP);
    check("dnat: to 192.168.77.2:53", m == n && a4(got + 16) == GUEST && p16(got + 22) == 53 && a4(got + 12) == REMOTE &&
          sums_ok(got, m));
    n = udp4(p, GUEST, 53, REMOTE, 7000, 64);
    put(ti, p, n);
    m = next4(to, IPPROTO_UDP);
    check("its answer: from 10.78.0.1:5353", m == n && a4(got + 12) == OUT_GW && p16(got + 20) == 5353 && sums_ok(got, m));
    /* new from outside to a guest, not the dnat's port: the forward filter drops it */
    n = udp4(p, REMOTE, 7001, GUEST, 4001, 64);
    put(to, p, n);
    check("new from outside to a guest: dropped by the forward filter", next4(ti, IPPROTO_UDP) == 0);
    /* a raw chain (-300, before NAT) dropping what comes for the guest from outside, as Docker's: not the answers */
    n = udp4(p, REMOTE, 7002, GUEST, 53, 64);
    put(to, p, n);
    check("sent to the guest's 53 itself: passes", next4(ti, IPPROTO_UDP) == n);
    chain_prio = -300;
    batch_begin();
    m_chain("nat4", "raw", NF_INET_PRE_ROUTING, NF_ACCEPT);
    rule_begin("nat4", "raw");
    e_meta(NFT_META_IIF);
    e_cmp(&oi, 4);
    e_payload(NFT_PAYLOAD_NETWORK_HEADER, 16, 4);
    e_cmp(&to_a, 4);
    e_verdict(NF_DROP, 0);
    rule_end();
    batch_end();
    chain_prio = 0;
    check("a raw chain taken", talk() == 0);
    n = udp4(p, REMOTE, 7003, GUEST, 53, 64);
    put(to, p, n);
    check("sent to the guest itself: dropped before NAT", next4(ti, IPPROTO_UDP) == 0);
    n = udp4(p, REMOTE, 53, OUT_GW, 4000, 64);
    put(to, p, n);
    check("an answer, not yet the guest's there: passes", next4(ti, IPPROTO_UDP) == n && a4(got + 16) == GUEST);

    /* where NAT cannot run: refused */
    batch_begin();
    rule_begin("nat4", "fwd");
    nest_end(expr("masq"));
    rule_end();
    batch_end();
    check("masquerade in a filter chain: EOPNOTSUPP", talk() == -EOPNOTSUPP);
    batch_begin();
    rule_begin("nat4", "post");
    e_imm(NFT_REG_1, &to_a, 4);
    el = expr("nat"), d = nest(NFTA_EXPR_DATA);
    a32(NFTA_NAT_TYPE, NFT_NAT_DNAT);
    a32(NFTA_NAT_FAMILY, NFPROTO_IPV4);
    a32(NFTA_NAT_REG_ADDR_MIN, NFT_REG_1);
    nest_end(d);
    nest_end(el);
    rule_end();
    batch_end();
    check("dnat at postrouting: EOPNOTSUPP", talk() == -EOPNOTSUPP);
    /* a published port, as Docker's: dnat of 7070 for who comes from outside;
       over lo the connection is known by then and reaches the listener here,
       however many closed ones are still remembered */
    batch_begin();
    rule_begin("nat4", "pre");
    uint8_t tcp = IPPROTO_TCP;
    uint16_t pub = htons(7070);
    e_meta(NFT_META_L4PROTO);
    e_cmp(&tcp, 1);
    e_payload(NFT_PAYLOAD_TRANSPORT_HEADER, 2, 2);
    e_cmp(&pub, 2);
    e_imm(NFT_REG_1, &to_a, 4);
    e_imm(NFT_REG_2, &to_p, 2);
    el = expr("nat"), d = nest(NFTA_EXPR_DATA);
    a32(NFTA_NAT_TYPE, NFT_NAT_DNAT);
    a32(NFTA_NAT_FAMILY, NFPROTO_IPV4);
    a32(NFTA_NAT_REG_ADDR_MIN, NFT_REG_1);
    a32(NFTA_NAT_REG_PROTO_MIN, NFT_REG_2);
    nest_end(d);
    nest_end(el);
    rule_end();
    batch_end();
    check("a dnat of tcp 7070 taken", talk() == 0);
    many_over_lo(10000);

    batch_begin();
    m_table(NFT_MSG_DELTABLE, "nat4");
    batch_end();
    check("the NAT table deleted", talk() == 0);
    fam = NFPROTO_INET;
    sysctl_w("/proc/sys/net/ipv4/ip_forward", "0");
    (void)ii;
    close(ti);
    close(to);
}

int main(void)
{
    lo_up();
    fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_NETFILTER);
    check("the socket opens", fd >= 0);
    if (fd < 0)
        return 1;
    struct sockaddr_nl sa = { .nl_family = AF_NETLINK };
    check("bind", bind(fd, (struct sockaddr *)&sa, sizeof sa) == 0);
    int rcv = 1 << 20;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof rcv);

    check("before: 7101 reaches", reaches(7101) == 1);

    /* a table; input drops udp 7101 (counted), output drops udp 7102 */
    batch_begin();
    m_table(NFT_MSG_NEWTABLE, "nfttest");
    m_chain("nfttest", "in", NF_INET_LOCAL_IN, NF_ACCEPT);
    m_chain("nfttest", "out", NF_INET_LOCAL_OUT, NF_ACCEPT);
    udp_port_rule("nfttest", "in", 7101, NF_DROP, 1);
    udp_port_rule("nfttest", "out", 7102, NF_DROP, 0);
    batch_end();
    int e = talk();
    check("the ruleset taken", e == 0);
    if (e)
        printf("nfttest: batch: %d\n", e);

    int r = reaches(7101);
    check("input: 7101 dropped", r == 0);
    r = reaches(7102);
    check("output: 7102 refused with EPERM", r == -EPERM);
    check("7103 untouched", reaches(7103) == 1);

    check("one table dumped", dump(NFT_MSG_GETTABLE) == 1 && seen_has("nfttest", 8));
    check("two chains dumped", dump(NFT_MSG_GETCHAIN) == 2 && seen_has("in", 3) && seen_has("out", 4));
    check("two rules dumped", dump(NFT_MSG_GETRULE) == 2);
    uint64_t c = first_counter();
    check("the counter counted the drop", c == 1);
    if (c != 1)
        printf("nfttest: counter %llu\n", (unsigned long long)c);

    /* all or nothing: a chain, then a rule with a lookup (a set): refused whole */
    batch_begin();
    m_chain("nfttest", "never", -1, 0);
    rule_begin("nfttest", "in");
    {
        size_t el = expr("lookup"), d = nest(NFTA_EXPR_DATA);
        astr(NFTA_LOOKUP_SET, "nosuchset");
        a32(NFTA_LOOKUP_SREG, NFT_REG_1);
        nest_end(d);
        nest_end(el);
    }
    rule_end();
    batch_end();
    e = talk();
    check("a batch with a lookup refused", e != 0);
    check("... whole: its chain not there", dump(NFT_MSG_GETCHAIN) == 2 && !seen_has("never", 6));

    /* a loop: a jumps to b, b to a */
    batch_begin();
    m_chain("nfttest", "a", -1, 0);
    m_chain("nfttest", "b", -1, 0);
    rule_begin("nfttest", "a");
    e_verdict(NFT_JUMP, "b");
    rule_end();
    rule_begin("nfttest", "b");
    e_verdict(NFT_JUMP, "a");
    rule_end();
    batch_end();
    check("a jump loop: ELOOP", talk() == -ELOOP);

    /* a jump that is not a loop: in jumps to sub, which drops 7104 */
    batch_begin();
    m_chain("nfttest", "sub", -1, 0);
    udp_port_rule("nfttest", "sub", 7104, NF_DROP, 0);
    rule_begin("nfttest", "in");
    e_verdict(NFT_JUMP, "sub");
    rule_end();
    batch_end();
    check("a jump taken", talk() == 0);
    check("dropped in the chain jumped to", reaches(7104) == 0);
    check("... and back: 7103 still", reaches(7103) == 1);

    /* a policy drop with 7105 accepted: 7106 never arrives */
    batch_begin();
    m_table(NFT_MSG_NEWTABLE, "nftpol");
    m_chain("nftpol", "in", NF_INET_LOCAL_IN, NF_DROP);
    udp_port_rule("nftpol", "in", 7105, NF_ACCEPT, 0);
    batch_end();
    check("a policy drop taken", talk() == 0);
    check("accepted: 7105", reaches(7105) == 1);
    check("the policy: 7106 dropped", reaches(7106) == 0);

    /* the tables gone: everything passes */
    batch_begin();
    m_table(NFT_MSG_DELTABLE, "nftpol");
    m_table(NFT_MSG_DELTABLE, "nfttest");
    batch_end();
    check("the tables deleted", talk() == 0);
    check("none left", dump(NFT_MSG_GETTABLE) == 0);
    check("7101 again", reaches(7101) == 1);
    check("7102 again", reaches(7102) == 1);
    check("7106 again", reaches(7106) == 1);

    /* connection tracking: policy drop, established and related accepted,
       udp 7300 accepted; a reply to a client's port gets in, a new packet
       to that port does not */
    batch_begin();
    m_table(NFT_MSG_NEWTABLE, "nftct");
    m_chain("nftct", "in", NF_INET_LOCAL_IN, NF_DROP);
    rule_begin("nftct", "in");
    e_ct_state(NF_CT_STATE_BIT(IP_CT_ESTABLISHED) | NF_CT_STATE_BIT(IP_CT_RELATED));
    e_verdict(NF_ACCEPT, 0);
    rule_end();
    udp_port_rule("nftct", "in", 7300, NF_ACCEPT, 0);
    batch_end();
    e = talk();
    check("a ct ruleset taken", e == 0);
    if (e)
        printf("nfttest: ct batch: %d\n", e);
    {
        int srv = udp_bound(7300), cli = udp_bound(7301);
        struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(7300), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
        struct sockaddr_in back;
        socklen_t bl = sizeof back;
        char x[8];
        struct pollfd p = { srv, POLLIN, 0 };
        check("ct: the request sent", sendto(cli, "q", 1, 0, (struct sockaddr *)&to, sizeof to) == 1);
        int got = poll(&p, 1, 300) > 0 && recvfrom(srv, x, sizeof x, 0, (struct sockaddr *)&back, &bl) == 1;
        check("ct: the new one accepted (7300)", got);
        if (got) {
            sendto(srv, "a", 1, 0, (struct sockaddr *)&back, bl);
            struct pollfd pc = { cli, POLLIN, 0 };
            check("ct: the reply gets in, established", poll(&pc, 1, 300) > 0);
        }
        close(srv);
        close(cli);
    }
    check("ct: a new one to 7301 does not", reaches(7301) == 0);
    batch_begin();
    m_table(NFT_MSG_DELTABLE, "nftct");
    batch_end();
    check("the ct table deleted", talk() == 0);

    /* sets: an anonymous one { 7400, 7402 } (by its id, as nft does), a
       named interval one 7410-7419, later 7430 added; an inverted lookup */
    batch_begin();
    m_table(NFT_MSG_NEWTABLE, "nftset");
    m_chain("nftset", "in", NF_INET_LOCAL_IN, NF_ACCEPT);
    m_set("nftset", "__set%d", NFT_SET_ANONYMOUS | NFT_SET_CONSTANT, 1);
    {
        int p[] = { 7400, 7402 };
        m_elems(NFT_MSG_NEWSETELEM, "nftset", "__set%d", 1, p, 0, 2);
    }
    lookup_rule("nftset", "in", "__set%d", 1, 0);
    m_set("nftset", "range", NFT_SET_INTERVAL, 2);
    {
        int p[] = { 0, 7410, 7420 }, f[] = { NFT_SET_ELEM_INTERVAL_END, 0, NFT_SET_ELEM_INTERVAL_END };
        m_elems(NFT_MSG_NEWSETELEM, "nftset", "range", 0, p, f, 3);
    }
    lookup_rule("nftset", "in", "range", 0, 0);
    m_set("nftset", "keep", 0, 3);
    {
        int p[] = { 7440, 7441, 7442, 7443, 7444, 7445, 7446, 7447, 7448, 7449, 7450 };
        m_elems(NFT_MSG_NEWSETELEM, "nftset", "keep", 0, p, 0, 11);
    }
    batch_end();
    e = talk();
    check("sets taken", e == 0);
    if (e)
        printf("nfttest: set batch: %d\n", e);
    check("anonymous set: 7400 dropped", reaches(7400) == 0);
    check("anonymous set: 7401 not", reaches(7401) == 1);
    check("anonymous set: 7402 dropped", reaches(7402) == 0);
    check("interval: 7409 not", reaches(7409) == 1);
    check("interval: 7410 dropped", reaches(7410) == 0);
    check("interval: 7419 dropped", reaches(7419) == 0);
    check("interval: 7420 not", reaches(7420) == 1);
    check("7430 not yet", reaches(7430) == 1);
    batch_begin();
    {
        int p[] = { 7430, 7431 }, f[] = { 0, NFT_SET_ELEM_INTERVAL_END };
        m_elems(NFT_MSG_NEWSETELEM, "nftset", "range", 0, p, f, 2);
    }
    batch_end();
    check("an element added", talk() == 0);
    check("7430 now dropped", reaches(7430) == 0);
    batch_begin();
    {
        int p[] = { 7401 };
        m_elems(NFT_MSG_NEWSETELEM, "nftset", "__set0", 0, p, 0, 1);
    }
    batch_end();
    check("a constant set: EBUSY", talk() == -EBUSY);
    batch_begin();
    begin(NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_DELSET, NLM_F_ACK, NFPROTO_INET);
    astr(NFTA_SET_TABLE, "nftset");
    astr(NFTA_SET_NAME, "range");
    end();
    batch_end();
    check("a set in use: EBUSY", talk() == -EBUSY);
    /* not this one: everything but 7440..7450 dropped, in a chain of its own */
    batch_begin();
    m_chain("nftset", "inv", NF_INET_LOCAL_IN, NF_ACCEPT);
    lookup_rule("nftset", "inv", "keep", 0, 1);
    batch_end();
    check("an inverted lookup taken", talk() == 0);
    check("inverted: 7445 passes", reaches(7445) == 1);
    check("inverted: 7451 dropped", reaches(7451) == 0);
    /* the anonymous set goes with its rule: flush the chain */
    batch_begin();
    begin(NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_DELRULE, NLM_F_ACK, NFPROTO_INET);
    astr(NFTA_RULE_TABLE, "nftset");
    astr(NFTA_RULE_CHAIN, "in");
    end();
    batch_end();
    check("the chain flushed", talk() == 0);
    begin(NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_GETSET, NLM_F_DUMP, NFPROTO_UNSPEC);
    end();
    send(fd, buf, len, 0);
    len = 0;
    {
        ssize_t r = recv(fd, rbuf, sizeof rbuf, 0);
        int has_anon = r > 0 && memmem(rbuf, (size_t)r, "__set0", 7) != 0;
        int has_range = r > 0 && memmem(rbuf, (size_t)r, "range", 6) != 0;
        check("the anonymous set gone with its rule; named ones kept", !has_anon && has_range);
    }
    batch_begin();
    m_table(NFT_MSG_DELTABLE, "nftset");
    batch_end();
    check("the set table deleted", talk() == 0);

    /* reject: tcp 7500 with a reset (connect refused at once), udp 7501
       with an ICMP port unreachable (seen on a raw socket) */
    batch_begin();
    m_table(NFT_MSG_NEWTABLE, "nftrej");
    m_chain("nftrej", "in", NF_INET_LOCAL_IN, NF_ACCEPT);
    reject_rule("nftrej", "in", IPPROTO_TCP, 7500, NFT_REJECT_TCP_RST, 0);
    reject_rule("nftrej", "in", IPPROTO_UDP, 7501, NFT_REJECT_ICMPX_UNREACH, NFT_REJECT_ICMPX_PORT_UNREACH);
    batch_end();
    e = talk();
    check("reject rules taken", e == 0);
    {
        int l = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), one = 1;
        setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(7500), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
        bind(l, (struct sockaddr *)&a, sizeof a);
        listen(l, 4);
        int c = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        errno = 0;
        int r = connect(c, (struct sockaddr *)&a, sizeof a);
        check("reject with tcp reset: ECONNREFUSED", r < 0 && errno == ECONNREFUSED);
        close(c);
        close(l);
        int raw = socket(AF_INET, SOCK_RAW | SOCK_CLOEXEC, IPPROTO_ICMP);
        int u = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        a.sin_port = htons(7501);
        sendto(u, "x", 1, 0, (struct sockaddr *)&a, sizeof a);
        int got = 0;
        struct pollfd p = { raw, POLLIN, 0 };
        while (!got && poll(&p, 1, 300) > 0) {
            unsigned char pk[256];
            ssize_t k = recv(raw, pk, sizeof pk, 0);
            if (k >= 28) {
                size_t hl = (size_t)(pk[0] & 15) * 4;
                got = pk[hl] == 3 && pk[hl + 1] == 3;
            }
            if (k <= 0)
                break;
        }
        check("reject with icmpx port-unreachable: type 3 code 3 back", got);
        close(u);
        close(raw);
    }
    batch_begin();
    m_table(NFT_MSG_DELTABLE, "nftrej");
    batch_end();
    check("the reject table deleted", talk() == 0);

    /* iptables-nft's: the revision probe, then a rule of an xtables match and target */
    {
        uint32_t rev = htonl(0), type = htonl(0);
        begin(NFNL_SUBSYS_NFT_COMPAT << 8 | NFNL_MSG_COMPAT_GET, 0, NFPROTO_IPV4);
        astr(NFTA_COMPAT_NAME, "tcp");
        attr(NFTA_COMPAT_REV, &rev, 4);
        attr(NFTA_COMPAT_TYPE, &type, 4);
        end();
        check("compat probe: tcp revision 0 there", talk() == 0);
        begin(NFNL_SUBSYS_NFT_COMPAT << 8 | NFNL_MSG_COMPAT_GET, 0, NFPROTO_IPV4);
        astr(NFTA_COMPAT_NAME, "nosuchmatch");
        attr(NFTA_COMPAT_REV, &rev, 4);
        attr(NFTA_COMPAT_TYPE, &type, 4);
        end();
        check("compat probe: an unknown match ENOENT", talk() == -ENOENT);

        batch_begin();
        m_table(NFT_MSG_NEWTABLE, "nftxt");
        m_chain("nftxt", "in", NF_INET_LOCAL_IN, NF_ACCEPT);
        rule_begin("nftxt", "in");
        size_t el = expr("match"), d = nest(NFTA_EXPR_DATA);
        astr(NFTA_MATCH_NAME, "tcp");
        a32(NFTA_MATCH_REV, 0);
        uint16_t tcpinfo[6] = { 0, 65535, 7502, 7502, 0, 0 };   /* spts, dpts; option, flags, invflags: 0 */
        attr(NFTA_MATCH_INFO, tcpinfo, sizeof tcpinfo);
        nest_end(d);
        nest_end(el);
        el = expr("target");
        d = nest(NFTA_EXPR_DATA);
        astr(NFTA_TARGET_NAME, "REJECT");
        a32(NFTA_TARGET_REV, 0);
        uint32_t with = 7;              /* IPT_TCP_RESET */
        attr(NFTA_TARGET_INFO, &with, 4);
        nest_end(d);
        nest_end(el);
        rule_end();
        batch_end();
        check("an xtables tcp match and REJECT target taken", talk() == 0);
        int l = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), one = 1;
        setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(7502), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
        bind(l, (struct sockaddr *)&a, sizeof a);
        listen(l, 4);
        int c = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        errno = 0;
        int r = connect(c, (struct sockaddr *)&a, sizeof a);
        check("xtables REJECT --reject-with tcp-reset: ECONNREFUSED", r < 0 && errno == ECONNREFUSED);
        close(c);
        a.sin_port = htons(7503);       /* another port: the match is not taken */
        bind(l = (close(l), socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)), (struct sockaddr *)&a, sizeof a);
        listen(l, 4);
        c = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        check("xtables tcp match: another port passes", connect(c, (struct sockaddr *)&a, sizeof a) == 0);
        close(c);
        close(l);

        batch_begin();
        rule_begin("nftxt", "in");
        el = expr("match");
        d = nest(NFTA_EXPR_DATA);
        astr(NFTA_MATCH_NAME, "nosuchmatch");
        a32(NFTA_MATCH_REV, 0);
        attr(NFTA_MATCH_INFO, tcpinfo, 4);
        nest_end(d);
        nest_end(el);
        rule_end();
        batch_end();
        check("an unknown xtables match refused: EOPNOTSUPP", talk() == -EOPNOTSUPP);
        batch_begin();
        m_table(NFT_MSG_DELTABLE, "nftxt");
        batch_end();
        check("the xtables table deleted", talk() == 0);
    }

    /* a nat chain (0166: libvirt makes one for every network): taken empty; a rule in it, or a drop policy, refused */
    {
        chain_type = "nat";
        batch_begin();
        m_table(NFT_MSG_NEWTABLE, "nftnat");
        m_chain("nftnat", "post", NF_INET_POST_ROUTING, NF_ACCEPT);
        batch_end();
        check("an empty nat chain taken", talk() == 0);
        batch_begin();
        rule_begin("nftnat", "post");
        nest_end(expr("counter"));
        rule_end();
        batch_end();
        check("a rule in a nat chain: EOPNOTSUPP", talk() == -EOPNOTSUPP);
        batch_begin();
        m_chain("nftnat", "pre", NF_INET_PRE_ROUTING, NF_DROP);
        batch_end();
        check("a nat chain's drop policy: EOPNOTSUPP", talk() == -EOPNOTSUPP);
        chain_type = "filter";
        batch_begin();
        m_table(NFT_MSG_DELTABLE, "nftnat");
        batch_end();
        check("the nat table deleted", talk() == 0);
    }

    /* IPv6 (0165): an inet table's rule on IPv6 packets: ip6 daddr ::1, tcp dport 7504: reset */
    {
        batch_begin();
        m_table(NFT_MSG_NEWTABLE, "nft6");
        m_chain("nft6", "in", NF_INET_LOCAL_IN, NF_ACCEPT);
        rule_begin("nft6", "in");
        uint8_t fam = NFPROTO_IPV6, tcp = IPPROTO_TCP;
        e_meta(NFT_META_NFPROTO);
        e_cmp(&fam, 1);
        e_payload(NFT_PAYLOAD_NETWORK_HEADER, 24, 16);     /* the destination */
        struct in6_addr lo = IN6ADDR_LOOPBACK_INIT;
        e_cmp(&lo, 16);
        e_meta(NFT_META_L4PROTO);
        e_cmp(&tcp, 1);
        e_payload(NFT_PAYLOAD_TRANSPORT_HEADER, 2, 2);
        uint16_t port = htons(7504);
        e_cmp(&port, 2);
        size_t el = expr("reject"), d = nest(NFTA_EXPR_DATA);
        a32(NFTA_REJECT_TYPE, NFT_REJECT_TCP_RST);
        nest_end(d);
        nest_end(el);
        rule_end();
        batch_end();
        check("an IPv6 rule taken", talk() == 0);
        int one = 1;
        int l6 = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC, 0);
        setsockopt(l6, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        struct sockaddr_in6 a6 = { .sin6_family = AF_INET6, .sin6_port = htons(7504), .sin6_addr = IN6ADDR_ANY_INIT };
        check("[::]:7504 listens", bind(l6, (struct sockaddr *)&a6, sizeof a6) == 0 && listen(l6, 4) == 0);
        a6.sin6_addr = lo;
        int c = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC, 0);
        errno = 0;
        check("to [::1]:7504: reset (ECONNREFUSED)", connect(c, (struct sockaddr *)&a6, sizeof a6) < 0 && errno == ECONNREFUSED);
        close(c);
        struct sockaddr_in a4 = { .sin_family = AF_INET, .sin_port = htons(7504), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
        c = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        check("to 127.0.0.1:7504 (the same socket): not IPv6, passes", connect(c, (struct sockaddr *)&a4, sizeof a4) == 0);
        close(c);
        close(l6);
        batch_begin();
        m_table(NFT_MSG_DELTABLE, "nft6");
        batch_end();
        check("the IPv6 table deleted", talk() == 0);
    }

    nat_part();

    batch_begin();
    m_table(NFT_MSG_DELTABLE, "nfttest");
    batch_end();
    check("delete what is not there: ENOENT", talk() == -ENOENT);

    if (geteuid() == 0) {
        pid_t ch = fork();
        if (ch == 0) {
            if (setuid(65534) < 0)
                _exit(1);
            fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_NETFILTER);
            if (fd < 0)
                _exit(2);
            batch_begin();
            m_table(NFT_MSG_NEWTABLE, "nope");
            batch_end();
            _exit(talk() == -EPERM ? 0 : 3);
        }
        int st;
        waitpid(ch, &st, 0);
        check("EPERM without CAP_NET_ADMIN", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
    if (!bad)
        printf("nfttest: ok\n");
    return bad;
}

/* Rainyday: netlink with much to say (ticket 0164). A firewall ruleset of
   thousands of rules goes in one batch (past 64 KiB) and its dump comes
   back whole, to the end: a dump was cut at 64 packets, its end with it,
   and the reader waited for ever. Each of 3000 messages that ask for an
   ACK gets one. Messages to a group that find no room are not lost in
   silence: ENOBUFS, once, before those that are there, unless
   NETLINK_NO_ENOBUFS. SO_RCVBUF says how many wait, a UDP socket's too.
   "nlbigtest: ok". The same on Linux (the rules where nf_tables is). Root,
   or unshare -rn. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <linux/netfilter.h>
#include <linux/netfilter/nf_tables.h>
#include <linux/netfilter/nfnetlink.h>
#include <linux/netlink.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifndef NETLINK_NO_ENOBUFS
#define NETLINK_NO_ENOBUFS 5
#endif
#define RULES 6000

static int bad;
static void check(const char *what, int ok, long got)
{
    if (!ok) {
        printf("nlbigtest: FAIL %s (%ld, errno %d)\n", what, got, errno);
        bad = 1;
    }
}

static long ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static char buf[2 << 20], rbuf[65536];
static size_t len, msg_at;
static uint32_t seq = 1;

static void begin(uint16_t type, uint16_t flags)
{
    msg_at = len;
    struct nlmsghdr *h = (struct nlmsghdr *)(buf + len);
    memset(h, 0, NLMSG_HDRLEN + 4);
    h->nlmsg_type = type, h->nlmsg_flags = NLM_F_REQUEST | flags, h->nlmsg_seq = seq++;
    struct nfgenmsg *g = NLMSG_DATA(h);
    g->nfgen_family = NFPROTO_IPV4;
    g->res_id = htons(type == NFNL_MSG_BATCH_BEGIN || type == NFNL_MSG_BATCH_END ? NFNL_SUBSYS_NFTABLES : 0);
    len += NLMSG_HDRLEN + 4;
}
static void end(void)
{
    ((struct nlmsghdr *)(buf + msg_at))->nlmsg_len = (uint32_t)(len - msg_at);
}
static void attr(uint16_t type, const void *d, size_t n)
{
    struct nlattr *a = (struct nlattr *)(buf + len);
    a->nla_type = type, a->nla_len = (uint16_t)(NLA_HDRLEN + n);
    memset(a + 1, 0, NLA_ALIGN(n));
    if (n)
        memcpy(a + 1, d, n);
    len += NLA_HDRLEN + NLA_ALIGN(n);
}
static void a32(uint16_t type, uint32_t v) { v = htonl(v); attr(type, &v, 4); }
static void astr(uint16_t type, const char *s) { attr(type, s, strlen(s) + 1); }
static size_t nest(uint16_t type) { size_t at = len; attr(type | NLA_F_NESTED, 0, 0); return at; }
static void nest_end(size_t at) { ((struct nlattr *)(buf + at))->nla_len = (uint16_t)(len - at); }
#define NFT(t) (NFNL_SUBSYS_NFTABLES << 8 | (t))

/* udp dport PORT drop */
static void rule(int port, uint16_t flags)
{
    begin(NFT(NFT_MSG_NEWRULE), NLM_F_CREATE | NLM_F_APPEND | flags);
    astr(NFTA_RULE_TABLE, "big");
    astr(NFTA_RULE_CHAIN, "in");
    size_t all = nest(NFTA_RULE_EXPRESSIONS), el, d, v, w;
    el = nest(NFTA_LIST_ELEM);
    astr(NFTA_EXPR_NAME, "payload");
    d = nest(NFTA_EXPR_DATA);
    a32(NFTA_PAYLOAD_DREG, NFT_REG_1);
    a32(NFTA_PAYLOAD_BASE, NFT_PAYLOAD_TRANSPORT_HEADER);
    a32(NFTA_PAYLOAD_OFFSET, 2);
    a32(NFTA_PAYLOAD_LEN, 2);
    nest_end(d), nest_end(el);
    el = nest(NFTA_LIST_ELEM);
    astr(NFTA_EXPR_NAME, "cmp");
    d = nest(NFTA_EXPR_DATA);
    a32(NFTA_CMP_SREG, NFT_REG_1);
    a32(NFTA_CMP_OP, NFT_CMP_EQ);
    v = nest(NFTA_CMP_DATA);
    uint16_t p = htons((uint16_t)port);
    attr(NFTA_DATA_VALUE, &p, 2);
    nest_end(v), nest_end(d), nest_end(el);
    el = nest(NFTA_LIST_ELEM);
    astr(NFTA_EXPR_NAME, "immediate");
    d = nest(NFTA_EXPR_DATA);
    a32(NFTA_IMMEDIATE_DREG, NFT_REG_VERDICT);
    v = nest(NFTA_IMMEDIATE_DATA), w = nest(NFTA_DATA_VERDICT);
    a32(NFTA_VERDICT_CODE, NF_DROP);
    nest_end(w), nest_end(v), nest_end(d), nest_end(el);
    nest_end(all);
    end();
}

/* answers until the end of a dump, or `want` ACKs, or 10 s of nothing: how
   many messages of type, or ACKs; *err: the first error */
static long answers(int fd, int type, long want, int *err)
{
    long n = 0;
    *err = 0;
    for (;;) {
        ssize_t r = recv(fd, rbuf, sizeof rbuf, 0);
        if (r < 0) {
            *err = -errno;
            return n;
        }
        for (struct nlmsghdr *h = (struct nlmsghdr *)rbuf; NLMSG_OK(h, r); h = NLMSG_NEXT(h, r)) {
            if (h->nlmsg_type == NLMSG_DONE)
                return n;
            if (h->nlmsg_type == NLMSG_ERROR) {
                int e = ((struct nlmsgerr *)NLMSG_DATA(h))->error;
                if (e) {
                    *err = e;
                    return n;
                }
                if (++n == want)
                    return n;
            } else if (type && h->nlmsg_type == type) {
                n++;
            }
        }
    }
}

static int sends(int fd)
{
    struct iovec v = { buf, len };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
    size_t n = len;
    len = 0;
    return sendmsg(fd, &m, 0) == (ssize_t)n;
}

static void ruleset(void)
{
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_NETFILTER), e;
    struct sockaddr_nl sa = { .nl_family = AF_NETLINK };
    if (fd < 0 || bind(fd, (void *)&sa, sizeof sa)) {
        printf("nlbigtest: (no nf_tables here)\n");
        return;
    }
    struct timeval tv = { 10, 0 };
    int room = 4 << 20;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &room, sizeof room);
    setsockopt(fd, SOL_SOCKET, SO_SNDBUFFORCE, &room, sizeof room);
    setsockopt(fd, SOL_SOCKET, SO_RCVBUFFORCE, &room, sizeof room);
    int forced = 0;
    socklen_t rl = sizeof forced;
    getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &forced, &rl);
    begin(NFNL_MSG_BATCH_BEGIN, 0), end();
    begin(NFT(NFT_MSG_NEWTABLE), NLM_F_CREATE);
    astr(NFTA_TABLE_NAME, "big"), end();
    begin(NFT(NFT_MSG_NEWCHAIN), NLM_F_CREATE | NLM_F_ACK);
    astr(NFTA_CHAIN_TABLE, "big");
    astr(NFTA_CHAIN_NAME, "in");
    size_t h = nest(NFTA_CHAIN_HOOK);
    a32(NFTA_HOOK_HOOKNUM, NF_INET_LOCAL_IN), a32(NFTA_HOOK_PRIORITY, 0), nest_end(h);
    a32(NFTA_CHAIN_POLICY, NF_ACCEPT);
    astr(NFTA_CHAIN_TYPE, "filter"), end();
    int per = forced >= 8 << 20 ? RULES : 800;      /* (unshare -rn: what SO_SNDBUF gives) */
    int made = 0;
    for (; made < per; made++)
        rule(1000 + made, 0);
    begin(NFNL_MSG_BATCH_END, 0), end();
    size_t size = len;
    long t = ms();
    check("a big batch sent", sends(fd), (long)size);
    long n = answers(fd, 0, 1, &e);
    if (e == -EOPNOTSUPP || e == -EINVAL) {
        printf("nlbigtest: (no nf_tables here)\n");
        close(fd);
        return;
    }
    check("... and taken", n == 1 && !e, e);
    while (made < RULES) {
        begin(NFNL_MSG_BATCH_BEGIN, 0), end();
        for (int i = 0; i < 800 && made < RULES; i++) {
            made++;
            rule(999 + made, made == RULES || i == 799 ? NLM_F_ACK : 0);
        }
        begin(NFNL_MSG_BATCH_END, 0), end();
        check("another batch", sends(fd) && answers(fd, 0, 1, &e) == 1 && !e, e);
    }
    printf("nlbigtest: (%d rules, %zu KiB in the first batch, %ld ms)\n", RULES, size >> 10, ms() - t);
    t = ms();
    begin(NFT(NFT_MSG_GETRULE), NLM_F_DUMP), end();
    check("a dump asked for", sends(fd), 0);
    n = answers(fd, NFT(NFT_MSG_NEWRULE), 0, &e);
    check("the dump whole, to its end", n == RULES && !e, n);
    printf("nlbigtest: (the dump %ld ms)\n", ms() - t);
    /* the last rule works */
    int a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(1000 + RULES - 1), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    bind(b, (void *)&to, sizeof to);
    sendto(a, "x", 1, 0, (void *)&to, sizeof to);
    struct pollfd p = { b, POLLIN, 0 };
    check("the last rule drops", poll(&p, 1, 100) == 0, 0);
    close(a), close(b);
    /* 3000 messages, an ACK for each */
    begin(NFNL_MSG_BATCH_BEGIN, 0), end();
    int acks = forced >= 8 << 20 ? 3000 : 200;
    for (int i = 0; i < acks; i++) {
        begin(NFT(NFT_MSG_NEWTABLE), NLM_F_CREATE | NLM_F_ACK);
        astr(NFTA_TABLE_NAME, "big"), end();
    }
    begin(NFNL_MSG_BATCH_END, 0), end();
    check("many messages sent", sends(fd), 0);
    n = answers(fd, 0, acks, &e);
    check("an ACK for each", n == acks && !e, n);
    begin(NFNL_MSG_BATCH_BEGIN, 0), end();
    begin(NFT(NFT_MSG_DELTABLE), NLM_F_ACK);
    astr(NFTA_TABLE_NAME, "big"), end();
    begin(NFNL_MSG_BATCH_END, 0), end();
    check("the table deleted", sends(fd) && answers(fd, 0, 1, &e) == 1 && !e, e);
    close(fd);
}

/* NETLINK_USERSOCK's group 1, 3000 messages that nobody reads */
static void group(int quiet, int force)
{
    int a = socket(AF_NETLINK, SOCK_RAW, NETLINK_USERSOCK), b = socket(AF_NETLINK, SOCK_RAW, NETLINK_USERSOCK);
    struct sockaddr_nl g = { .nl_family = AF_NETLINK, .nl_groups = 1 };
    if (b < 0 || bind(a, (void *)&g, sizeof g)) {
        printf("nlbigtest: (no NETLINK_USERSOCK here)\n");
        close(a), close(b);
        return;
    }
    int one = 1, room = 8 << 20;
    if (quiet)
        check("NETLINK_NO_ENOBUFS", setsockopt(a, SOL_NETLINK, NETLINK_NO_ENOBUFS, &one, sizeof one) == 0, 0);
    if (force && setsockopt(a, SOL_SOCKET, SO_RCVBUFFORCE, &room, sizeof room)) {
        printf("nlbigtest: (SO_RCVBUFFORCE: not here)\n");
        close(a), close(b);
        return;
    }
    char m[200];
    memset(m, 0, sizeof m);
    for (int i = 0; i < 3000; i++) {
        memcpy(m, &i, sizeof i);
        sendto(b, m, sizeof m, 0, (void *)&g, sizeof g);
    }
    struct pollfd p = { a, POLLIN, 0 };
    poll(&p, 1, 0);
    int lost = !quiet && !force;
    check(force ? "force: poll" : "poll: POLLERR if some are lost", !(p.revents & POLLERR) == !lost && (p.revents & POLLIN), p.revents);
    ssize_t r = recv(a, m, sizeof m, MSG_DONTWAIT);
    check(force ? "force: no error" : quiet ? "quiet: no error" : "lost ones told: ENOBUFS", lost ? r < 0 && errno == ENOBUFS : r == sizeof m, r);
    int n = r > 0, k, next = n, order = 1;
    while ((r = recv(a, m, sizeof m, MSG_DONTWAIT)) > 0) {
        memcpy(&k, m, sizeof k);
        order &= k == next++;
        n++;
    }
    check("... once", r < 0 && errno == EAGAIN, r);
    check("... the first ones are there, in order", order && (force ? n == 3000 : n > 100 && n < 3000), n);
    int i = 5000;
    memcpy(m, &i, sizeof i);
    sendto(b, m, sizeof m, 0, (void *)&g, sizeof g);
    r = recv(a, m, sizeof m, MSG_DONTWAIT);
    memcpy(&k, m, sizeof k);
    check("... and new ones come", r == sizeof m && k == 5000, r);
    close(a), close(b);
}

/* a message of 70000 bytes to a group: refused, or there; never "sent" and
   lost (ECONNREFUSED: the group has it, the kernel, port 0, takes none) */
static void wide(int proto)
{
    int a = socket(AF_NETLINK, SOCK_RAW, proto), b = socket(AF_NETLINK, SOCK_RAW, proto);
    struct sockaddr_nl g = { .nl_family = AF_NETLINK, .nl_groups = 2 };
    static char m[70000], got[70000];
    memset(m, 'w', sizeof m);
    if (b >= 0 && !bind(a, (void *)&g, sizeof g)) {
        ssize_t r = sendto(b, m, sizeof m, 0, (void *)&g, sizeof g);
        int e = errno;
        ssize_t n = recv(a, got, sizeof got, MSG_DONTWAIT);
        check("70000 bytes to a group: refused or there", r < 0 && e == EMSGSIZE ? n < 0
              : (r == sizeof m || e == ECONNREFUSED) && n == sizeof m && !memcmp(m, got, sizeof m), n);
    }
    close(a), close(b);
}

/* how many datagrams of size wait on a UDP socket */
static int udp_waits(int size, int room)
{
    int a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0), v = 0;
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t n = sizeof to, vn = sizeof v;
    if (!room)
        getsockopt(b, SOL_SOCKET, SO_RCVBUF, &v, &vn), check("SO_RCVBUF: the default", v == 212992, v);
    if (room) {
        check("SO_RCVBUF set", setsockopt(b, SOL_SOCKET, SO_RCVBUF, &room, sizeof room) == 0, room);
        int want = room > 212992 ? 2 * 212992 : room < 1152 ? 2304 : 2 * room, e = getsockopt(b, SOL_SOCKET, SO_RCVBUF, &v, &vn);
        check("... and read, doubled", e == 0 && (v == want || (room > 212992 && v == 2 * room)), v);  /* (rmem_max: 4 MiB since 6.17 or so) */
    }
    bind(b, (void *)&to, sizeof to);
    getsockname(b, (void *)&to, &n);
    static char m[2000];
    for (int i = 0; i < 2000; i++)
        sendto(a, m, (size_t)size, 0, (void *)&to, n);
    int k = 0;
    while (recv(b, m, sizeof m, MSG_DONTWAIT) >= 0)
        k++;
    close(a), close(b);
    return k;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    struct ifreq ifr = { .ifr_name = "lo" };
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    if (ioctl(u, SIOCGIFFLAGS, &ifr) == 0 && !(ifr.ifr_flags & IFF_UP)) {
        ifr.ifr_flags |= IFF_UP;
        ioctl(u, SIOCSIFFLAGS, &ifr);
    }
    close(u);
    int d = udp_waits(20, 0), big = udp_waits(20, 1 << 20), less = udp_waits(20, 20000), none = udp_waits(1000, 1);
    printf("nlbigtest: (UDP datagrams that wait: %d, %d with SO_RCVBUF 1 MiB, %d with 20000, %d with 1)\n", d, big, less, none);
    check("many small ones wait", d > 200 && d < 2000, d);
    check("more with a big SO_RCVBUF", big > d * 3 / 2, big);
    check("fewer with a small one", less > 10 && less < d, less);
    check("one always", none >= 1 && none < 8, none);
    group(0, 0);
    group(1, 0);
    group(0, 1);
    wide(NETLINK_USERSOCK);
    wide(NETLINK_KOBJECT_UEVENT);
    ruleset();
    printf("nlbigtest: %s\n", bad ? "FAILED" : "ok");
    return bad;
}

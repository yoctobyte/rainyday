/* Rainyday: nftables' netlink (NETLINK_NETFILTER). There is no packet
   filter yet, so the socket opens (systemd-networkd's check), the
   generation is told, every dump is empty, and a change in a batch is
   refused (EOPNOTSUPP), never taken and not enforced; deleting a table
   that is not there: ENOENT. Without CAP_NET_ADMIN: EPERM. (On Linux the
   NEWTABLE would succeed: this one is Rainyday's.) Prints "nfttest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <arpa/inet.h>
#include <linux/netlink.h>
#include <linux/netfilter.h>
#include <linux/netfilter/nfnetlink.h>
#include <linux/netfilter/nf_tables.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("nfttest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static char buf[8192];
static size_t len;

static void msg(uint16_t type, uint16_t flags, uint32_t seq, uint16_t res, const char *name)
{
    struct nlmsghdr *h = (struct nlmsghdr *)(buf + len);
    memset(h, 0, 64);
    h->nlmsg_type = type;
    h->nlmsg_flags = NLM_F_REQUEST | flags;
    h->nlmsg_seq = seq;
    struct nfgenmsg *g = NLMSG_DATA(h);
    g->nfgen_family = NFPROTO_INET;
    g->version = NFNETLINK_V0;
    g->res_id = htons(res);
    h->nlmsg_len = NLMSG_LENGTH(sizeof *g);
    if (name) {
        struct nlattr *a = (struct nlattr *)((char *)h + h->nlmsg_len);
        a->nla_type = NFTA_TABLE_NAME;
        a->nla_len = (uint16_t)(NLA_HDRLEN + strlen(name) + 1);
        strcpy((char *)a + NLA_HDRLEN, name);
        h->nlmsg_len += NLA_ALIGN(a->nla_len);
    }
    len += NLMSG_ALIGN(h->nlmsg_len);
}

/* send what is built; the answer to seq: its error (0: an ack or data), types seen */
static int talk(int fd, uint32_t want, int *types, int *ntypes)
{
    if (send(fd, buf, len, 0) != (ssize_t)len)
        return -1000;
    len = 0;
    int err = 1, n = 0;
    for (int round = 0; round < 8 && err == 1; round++) {
        ssize_t r = recv(fd, buf, sizeof buf, 0);
        if (r <= 0)
            return -1001;
        for (struct nlmsghdr *h = (struct nlmsghdr *)buf; NLMSG_OK(h, r); h = NLMSG_NEXT(h, r)) {
            if (h->nlmsg_seq != want)
                continue;
            if (types && n < 16)
                types[n++] = h->nlmsg_type;
            if (h->nlmsg_type == NLMSG_ERROR)
                err = ((struct nlmsgerr *)NLMSG_DATA(h))->error;
            else if (h->nlmsg_type == NLMSG_DONE || !(h->nlmsg_flags & NLM_F_MULTI))
                err = 0;
        }
    }
    if (ntypes)
        *ntypes = n;
    return err;
}

int main(void)
{
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_NETFILTER);
    check("the socket opens", fd >= 0);
    if (fd < 0)
        return 1;
    struct sockaddr_nl sa = { .nl_family = AF_NETLINK };
    check("bind", bind(fd, (struct sockaddr *)&sa, sizeof sa) == 0);

    int types[16], n = 0;
    msg(NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_GETGEN, 0, 1, 0, 0);
    int e = talk(fd, 1, types, &n);
    check("the generation", e == 0 && n >= 1 && types[0] == (NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_NEWGEN));

    msg(NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_GETTABLE, NLM_F_DUMP, 2, 0, 0);
    e = talk(fd, 2, types, &n);
    check("no tables", e == 0 && n == 1 && types[0] == NLMSG_DONE);

    /* a batch, as nft sends one: begin, a new table, end */
    msg(NFNL_MSG_BATCH_BEGIN, 0, 3, NFNL_SUBSYS_NFTABLES, 0);
    msg(NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_NEWTABLE, NLM_F_CREATE | NLM_F_ACK, 4, 0, "nfttest");
    msg(NFNL_MSG_BATCH_END, 0, 5, NFNL_SUBSYS_NFTABLES, 0);
    e = talk(fd, 4, 0, 0);
    check("a new table refused", e == -EOPNOTSUPP);

    msg(NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_GETTABLE, NLM_F_DUMP, 6, 0, 0);
    e = talk(fd, 6, types, &n);
    check("still none", e == 0 && n == 1 && types[0] == NLMSG_DONE);

    msg(NFNL_MSG_BATCH_BEGIN, 0, 7, NFNL_SUBSYS_NFTABLES, 0);
    msg(NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_DELTABLE, NLM_F_ACK, 8, 0, "nfttest");
    msg(NFNL_MSG_BATCH_END, 0, 9, NFNL_SUBSYS_NFTABLES, 0);
    check("delete what is not there", talk(fd, 8, 0, 0) == -ENOENT);

    if (geteuid() == 0) {
        pid_t c = fork();
        if (c == 0) {
            if (setuid(65534) < 0)
                _exit(1);
            int f = socket(AF_NETLINK, SOCK_RAW, NETLINK_NETFILTER);
            if (f < 0)
                _exit(2);
            msg(NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_GETTABLE, NLM_F_DUMP, 10, 0, 0);
            _exit(talk(f, 10, 0, 0) == -EPERM ? 0 : 3);
        }
        int st;
        waitpid(c, &st, 0);
        check("EPERM without CAP_NET_ADMIN", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
    if (!bad)
        printf("nfttest: ok\n");
    return bad;
}

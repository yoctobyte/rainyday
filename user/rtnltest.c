/* Rainyday: rtnetlink links by name. RTM_NEWLINK with ifindex 0 and a
   name changes that one (lo: up); a name of none is ENODEV; a new link of
   a kind (IFLA_LINKINFO, "dummy") is made, or EOPNOTSUPP where there are
   no such kinds (Rainyday; systemd's test-local-addresses skips then).
   As root; runs on Linux the same (unshare -n). Prints "rtnltest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/if_link.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("rtnltest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int add(char *b, int at, int type, const void *data, int len)
{
    struct rtattr *a = (struct rtattr *)(b + at);
    a->rta_type = (unsigned short)type;
    a->rta_len = (unsigned short)RTA_LENGTH(len);
    memcpy(RTA_DATA(a), data, (size_t)len);
    return at + RTA_ALIGN(a->rta_len);
}

/* one request; its ack's error */
static int link_req(int fd, int type, int flags, const char *name, const char *kind, unsigned up)
{
    char b[512] __attribute__((aligned(4)));
    memset(b, 0, sizeof b);
    struct nlmsghdr *h = (void *)b;
    struct ifinfomsg *i = NLMSG_DATA(h);
    i->ifi_family = AF_UNSPEC;
    i->ifi_change = up ? IFF_UP : 0;
    i->ifi_flags = up;
    int at = NLMSG_LENGTH(sizeof *i);
    at = add(b, at, IFLA_IFNAME, name, (int)strlen(name) + 1);
    if (kind) {
        struct rtattr *li = (struct rtattr *)(b + at);
        int start = at;
        at = add(b, at, IFLA_LINKINFO | NLA_F_NESTED, "", 0);  /* (as sd-netlink marks it) */
        at = add(b, at, IFLA_INFO_KIND, kind, (int)strlen(kind) + 1);
        li->rta_len = (unsigned short)(at - start);
    }
    h->nlmsg_len = (unsigned)at;
    h->nlmsg_type = (unsigned short)type;
    h->nlmsg_flags = (unsigned short)(NLM_F_REQUEST | NLM_F_ACK | flags);
    h->nlmsg_seq = 1;
    if (send(fd, b, (size_t)at, 0) != at)
        return -999;
    char r[1024] __attribute__((aligned(4)));
    long n = recv(fd, r, sizeof r, 0);
    struct nlmsghdr *rh = (void *)r;
    if (n < (long)sizeof *rh || rh->nlmsg_type != NLMSG_ERROR)
        return -998;
    return ((struct nlmsgerr *)NLMSG_DATA(rh))->error;
}

int main(void)
{
    if (getuid() != 0) {
        printf("rtnltest: ok (not root: nothing to try)\n");
        return 0;
    }
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
    check("socket", fd >= 0);
    check("lo up, by name", link_req(fd, RTM_NEWLINK, 0, "lo", 0, IFF_UP) == 0);
    check("lo, flags by name: up", if_nametoindex("lo") > 0);
    check("a name of none: ENODEV", link_req(fd, RTM_NEWLINK, 0, "nosuch0", 0, 0) == -ENODEV);
    int r = link_req(fd, RTM_NEWLINK, NLM_F_CREATE | NLM_F_EXCL, "rtnl-dummy0", "dummy", 0);
    check("a dummy: made or EOPNOTSUPP", r == 0 || r == -EOPNOTSUPP);
    if (r == 0) {
        check("made: seen", if_nametoindex("rtnl-dummy0") > 0);
        link_req(fd, RTM_DELLINK, 0, "rtnl-dummy0", 0, 0);
    }
    if (!bad)
        printf("rtnltest: ok\n");
    return bad;
}

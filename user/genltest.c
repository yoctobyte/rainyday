/* Rainyday: generic netlink, its controller (what dhcpcd does at start:
   NETLINK_GENERIC opened, bound, named; "nl80211" asked for, ENOENT when
   there is no Wi-Fi; "nlctrl" itself found, id 0x10, with its multicast
   group "notify" (0x10: sd-netlink joins it), which the socket joins). */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <linux/netlink.h>
#include <linux/genetlink.h>
#ifndef SOL_NETLINK
#define SOL_NETLINK 270
#endif

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("genltest: FAILED: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static int ask(int fd, const char *name, char *buf, int n)
{
    struct { struct nlmsghdr h; struct genlmsghdr g; char a[64]; } req;
    memset(&req, 0, sizeof req);
    struct nlattr *a = (struct nlattr *)req.a;
    a->nla_type = CTRL_ATTR_FAMILY_NAME;
    a->nla_len = (unsigned short)(NLA_HDRLEN + strlen(name) + 1);
    strcpy((char *)a + NLA_HDRLEN, name);
    req.h.nlmsg_type = GENL_ID_CTRL;
    req.h.nlmsg_flags = NLM_F_REQUEST;
    req.h.nlmsg_seq = 7;
    req.h.nlmsg_len = (unsigned)(NLMSG_HDRLEN + GENL_HDRLEN + NLA_ALIGN(a->nla_len));
    req.g.cmd = CTRL_CMD_GETFAMILY;
    req.g.version = 1;
    struct sockaddr_nl to = { .nl_family = AF_NETLINK };
    if (sendto(fd, &req, req.h.nlmsg_len, 0, (struct sockaddr *)&to, sizeof to) < 0)
        return -1;
    return (int)recv(fd, buf, n, 0);
}

int main(void)
{
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
    CHECK(fd >= 0, "socket: %s", strerror(errno));
    if (fd < 0)
        return 1;
    struct sockaddr_nl me = { .nl_family = AF_NETLINK };
    CHECK(bind(fd, (struct sockaddr *)&me, sizeof me) == 0, "bind: %s", strerror(errno));
    socklen_t len = sizeof me;
    CHECK(getsockname(fd, (struct sockaddr *)&me, &len) == 0 && me.nl_family == AF_NETLINK, "getsockname");
    char buf[4096];
    int n = ask(fd, "nl80211", buf, sizeof buf);
    struct nlmsghdr *h = (struct nlmsghdr *)buf;
    CHECK(n >= (int)(NLMSG_HDRLEN + sizeof(struct nlmsgerr)) && h->nlmsg_type == NLMSG_ERROR &&
          ((struct nlmsgerr *)NLMSG_DATA(h))->error == -ENOENT && h->nlmsg_seq == 7,
          "nl80211: not ENOENT (%d bytes, type %d)", n, n > 0 ? h->nlmsg_type : -1);
    n = ask(fd, "nlctrl", buf, sizeof buf);
    int id = -1, notify = -1;
    if (n > 0 && h->nlmsg_type == GENL_ID_CTRL) {
        struct nlattr *a = (struct nlattr *)((char *)NLMSG_DATA(h) + GENL_HDRLEN);
        int left = (int)h->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN;
        while (left >= NLA_HDRLEN && a->nla_len >= NLA_HDRLEN && a->nla_len <= left) {
            if (a->nla_type == CTRL_ATTR_FAMILY_ID)
                id = *(unsigned short *)((char *)a + NLA_HDRLEN);
            if ((a->nla_type & NLA_TYPE_MASK) == CTRL_ATTR_MCAST_GROUPS) {
                struct nlattr *g = (struct nlattr *)((char *)a + NLA_HDRLEN);     /* group 1 */
                if (a->nla_len >= 2 * NLA_HDRLEN && g->nla_len >= NLA_HDRLEN) {
                    struct nlattr *f = (struct nlattr *)((char *)g + NLA_HDRLEN);
                    int gl = g->nla_len - NLA_HDRLEN, gid = -1, named = 0;
                    while (gl >= NLA_HDRLEN && f->nla_len >= NLA_HDRLEN && f->nla_len <= gl) {
                        if (f->nla_type == CTRL_ATTR_MCAST_GRP_NAME)
                            named = strcmp((char *)f + NLA_HDRLEN, "notify") == 0;
                        if (f->nla_type == CTRL_ATTR_MCAST_GRP_ID)
                            gid = *(int *)((char *)f + NLA_HDRLEN);
                        gl -= NLA_ALIGN(f->nla_len);
                        f = (struct nlattr *)((char *)f + NLA_ALIGN(f->nla_len));
                    }
                    if (named)
                        notify = gid;
                }
            }
            left -= NLA_ALIGN(a->nla_len);
            a = (struct nlattr *)((char *)a + NLA_ALIGN(a->nla_len));
        }
    }
    CHECK(id == GENL_ID_CTRL, "nlctrl: family id %d", id);
    CHECK(notify == GENL_ID_CTRL, "nlctrl: notify group %d", notify);
    int g = notify;
    CHECK(setsockopt(fd, SOL_NETLINK, NETLINK_ADD_MEMBERSHIP, &g, sizeof g) == 0, "join notify: %s",
          strerror(errno));
    printf("genltest: nl80211 ENOENT, nlctrl id %#x\n", id);
    if (!fails)
        printf("genltest: ok\n");
    return fails != 0;
}

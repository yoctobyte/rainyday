/* Rainyday: generic netlink, its controller (what dhcpcd does at start:
   NETLINK_GENERIC opened, bound, named; "nl80211" asked for, ENOENT when
   there is no Wi-Fi; "nlctrl" itself found, id 0x10). */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <linux/netlink.h>
#include <linux/genetlink.h>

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
    int id = -1;
    if (n > 0 && h->nlmsg_type == GENL_ID_CTRL) {
        struct nlattr *a = (struct nlattr *)((char *)NLMSG_DATA(h) + GENL_HDRLEN);
        int left = (int)h->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN;
        while (left >= NLA_HDRLEN && a->nla_len >= NLA_HDRLEN && a->nla_len <= left) {
            if (a->nla_type == CTRL_ATTR_FAMILY_ID)
                id = *(unsigned short *)((char *)a + NLA_HDRLEN);
            left -= NLA_ALIGN(a->nla_len);
            a = (struct nlattr *)((char *)a + NLA_ALIGN(a->nla_len));
        }
    }
    CHECK(id == GENL_ID_CTRL, "nlctrl: family id %d", id);
    printf("genltest: nl80211 ENOENT, nlctrl id %#x\n", id);
    if (!fails)
        printf("genltest: ok\n");
    return fails != 0;
}

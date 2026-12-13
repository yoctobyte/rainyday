/* usersocktest: NETLINK_USERSOCK between programs, as Linux: a socket
   opens (systemd's test-resolved-link: netlink family 2); a message to
   another's port arrives, its sender's port in the address; to a group,
   every member but the sender has it (and the call says ECONNREFUSED: it
   goes on to port 0, the kernel, which has no USERSOCK socket); to the
   kernel, or to a port nobody has: ECONNREFUSED. Groups are CAP_NET_ADMIN's
   (as root here). Ticket 0070. Passes on Linux. */
#include <errno.h>
#include <linux/netlink.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("usersocktest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int open_at(unsigned groups, unsigned *port)
{
    int s = socket(AF_NETLINK, SOCK_RAW | SOCK_NONBLOCK, NETLINK_USERSOCK);
    struct sockaddr_nl a = { .nl_family = AF_NETLINK, .nl_groups = groups };
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) < 0)
        return -1;
    socklen_t l = sizeof a;
    getsockname(s, (struct sockaddr *)&a, &l);
    *port = a.nl_pid;
    return s;
}

static int send_to(int s, unsigned port, unsigned groups)
{
    struct { struct nlmsghdr h; char d[4]; } m;
    memset(&m, 0, sizeof m);
    m.h.nlmsg_len = sizeof m;
    m.h.nlmsg_type = 0x10;
    memcpy(m.d, "hi!", 4);
    struct sockaddr_nl a = { .nl_family = AF_NETLINK, .nl_pid = port, .nl_groups = groups };
    return (int)sendto(s, &m, sizeof m, 0, (struct sockaddr *)&a, sizeof a);
}

/* 1: a message came, from port from */
static int got(int s, unsigned from)
{
    char b[64];
    struct sockaddr_nl a;
    socklen_t l = sizeof a;
    long n = recvfrom(s, b, sizeof b, 0, (struct sockaddr *)&a, &l);
    return n == (long)sizeof(struct nlmsghdr) + 4 && a.nl_pid == from && memcmp(b + sizeof(struct nlmsghdr), "hi!", 4) == 0;
}

int main(void)
{
    unsigned pa, pb, pc;
    int a = open_at(1, &pa), b = open_at(1, &pb), c = open_at(0, &pc);
    check("open", a >= 0 && b >= 0 && c >= 0);
    check("to b's port", send_to(c, pb, 0) > 0 && got(b, pc));
    check("nothing to a", !got(a, pc) && errno == EAGAIN);
    check("to group 1: then the kernel's port, ECONNREFUSED", send_to(a, 0, 1) < 0 && errno == ECONNREFUSED);
    check("group 1 has it", got(b, pa));
    check("not back to its sender", !got(a, pa) && errno == EAGAIN);
    check("c is in no group", !got(c, pa) && errno == EAGAIN);
    check("to the kernel: ECONNREFUSED", send_to(a, 0, 0) < 0 && errno == ECONNREFUSED);
    check("to nobody's port: ECONNREFUSED", send_to(a, 0x7ffffff0, 0) < 0 && errno == ECONNREFUSED);
    printf("usersocktest: %s\n", bad ? "FAIL" : "ok");
    return bad;
}

/* Rainyday: unix_diag over NETLINK_SOCK_DIAG, one socket by its inode
   (systemd's af_unix_get_qlen): a listener's queue, 0, then 1 and 2 as
   clients connect, its backlog as the write queue; a wrong cookie ESTALE. Runs on Linux the same. Prints
   "unixdiagtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/sock_diag.h>
#include <linux/unix_diag.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("unixdiagtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

/* the queue of the socket fd (by its inode, cookie as given): 0 or -errno */
static int qlen(int nl, int fd, int bad_cookie, uint32_t *rq, uint32_t *wq, int *state)
{
    struct stat st;
    uint64_t cookie = 0;
    socklen_t cl = sizeof cookie;
    if (fstat(fd, &st) < 0 || getsockopt(fd, SOL_SOCKET, SO_COOKIE, &cookie, &cl) < 0)
        return -errno;
    if (bad_cookie)
        cookie += 12345;
    struct {
        struct nlmsghdr h;
        struct unix_diag_req r;
    } q;
    memset(&q, 0, sizeof q);
    q.h.nlmsg_len = sizeof q;
    q.h.nlmsg_type = SOCK_DIAG_BY_FAMILY;
    q.h.nlmsg_flags = NLM_F_REQUEST;
    q.r.sdiag_family = AF_UNIX;
    q.r.udiag_states = ~0u;
    q.r.udiag_ino = (uint32_t)st.st_ino;
    q.r.udiag_show = UDIAG_SHOW_RQLEN;
    q.r.udiag_cookie[0] = (uint32_t)cookie;
    q.r.udiag_cookie[1] = (uint32_t)(cookie >> 32);
    if (send(nl, &q, sizeof q, 0) != sizeof q)
        return -errno;
    char b[1024] __attribute__((aligned(4)));
    long n = recv(nl, b, sizeof b, 0);
    struct nlmsghdr *h = (void *)b;
    if (n < (long)sizeof *h)
        return -EIO;
    if (h->nlmsg_type == NLMSG_ERROR)
        return ((struct nlmsgerr *)NLMSG_DATA(h))->error;
    struct unix_diag_msg *m = NLMSG_DATA(h);
    *state = m->udiag_state;
    struct rtattr *a = (void *)(m + 1);
    int left = (int)h->nlmsg_len - NLMSG_LENGTH(sizeof *m);
    for (; RTA_OK(a, left); a = RTA_NEXT(a, left))
        if (a->rta_type == UNIX_DIAG_RQLEN) {
            struct unix_diag_rqlen *r = RTA_DATA(a);
            *rq = r->udiag_rqueue;
            *wq = r->udiag_wqueue;
            return 0;
        }
    return -ENODATA;
}

int main(void)
{
    int nl = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_SOCK_DIAG);
    check("NETLINK_SOCK_DIAG", nl >= 0);
    struct sockaddr_un a = { AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "/tmp/udiag.%d", getpid());
    int l = socket(AF_UNIX, SOCK_STREAM, 0);
    check("listen", bind(l, (void *)&a, sizeof a) == 0 && listen(l, 123) == 0);
    uint32_t rq = 99, wq = 0;
    int st = 0;
    check("queue 0", qlen(nl, l, 0, &rq, &wq, &st) == 0 && rq == 0 && wq == 123 && st == 10);
    int c1 = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    check("connect 1", connect(c1, (void *)&a, sizeof a) == 0);
    check("queue 1", qlen(nl, l, 0, &rq, &wq, &st) == 0 && rq == 1);
    int c2 = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    check("connect 2", connect(c2, (void *)&a, sizeof a) == 0);
    check("queue 2", qlen(nl, l, 0, &rq, &wq, &st) == 0 && rq == 2);
    check("a client: established", qlen(nl, c1, 0, &rq, &wq, &st) == 0 && st == 1);
    check("a wrong cookie: ESTALE", qlen(nl, l, 1, &rq, &wq, &st) == -ESTALE);
    close(c1), close(c2), close(l);
    unlink(a.sun_path);
    if (!bad)
        printf("unixdiagtest: ok\n");
    return bad;
}

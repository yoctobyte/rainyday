/* Rainyday: descriptors passed over AF_UNIX sockets (SCM_RIGHTS). A pipe's
   write end sent with a byte arrives as a new descriptor that writes into
   the same pipe; two sends with their own descriptors are read apart (a
   read stops where the next one's bytes begin); descriptors a plain
   read() passes, ones that do not fit the control buffer (MSG_CTRUNC),
   and ones still in flight when the socket closes are all let go (the
   pipe sees end of file); datagrams carry several; MSG_CMSG_CLOEXEC sets
   close-on-exec; a bad descriptor fails the send with EBADF. Prints
   "scmtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("scmtest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static int send_fds(int s, const char *data, size_t len, const int *fds, int n)
{
    struct iovec io = { (void *)data, len };
    char cbuf[CMSG_SPACE(sizeof(int) * 8)];
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    if (n) {
        memset(cbuf, 0, sizeof cbuf);
        m.msg_control = cbuf;
        m.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)n);
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)n);
        memcpy(CMSG_DATA(c), fds, sizeof(int) * (size_t)n);
    }
    return (int)sendmsg(s, &m, 0);
}

/* bytes read; the descriptors that came in fds (*n), flags in *mflags */
static int recv_fds(int s, char *data, size_t len, int *fds, int *n, size_t room, int flags, int *mflags)
{
    struct iovec io = { data, len };
    char cbuf[CMSG_SPACE(sizeof(int) * 8)];
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    m.msg_control = room ? cbuf : 0;
    m.msg_controllen = room;
    int r = (int)recvmsg(s, &m, flags);
    *n = 0;
    if (mflags)
        *mflags = m.msg_flags;
    if (r < 0 || !room)
        return r;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            int k = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            memcpy(fds + *n, CMSG_DATA(c), sizeof(int) * (size_t)k);
            *n += k;
        }
    return r;
}

/* a pipe whose write end only the socket holds: end of file once it lets go */
static int pipe_eof(int rfd)
{
    char c;
    fcntl(rfd, F_SETFL, O_NONBLOCK);
    return read(rfd, &c, 1) == 0;
}

int main(void)
{
    int sv[2], p[2], q[2], fds[8], n, fl;
    char buf[64];
    check("socketpair", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

    /* one descriptor, and it works */
    check("pipe", pipe(p) == 0);
    check("send one", send_fds(sv[0], "x", 1, &p[1], 1) == 1);
    close(p[1]);
    check("recv one", recv_fds(sv[1], buf, sizeof buf, fds, &n, CMSG_SPACE(sizeof(int) * 8), 0, 0) == 1 && n == 1
                          && buf[0] == 'x');
    check("a descriptor came", n == 1 && fds[0] >= 0);
    check("it writes into the pipe", n == 1 && write(fds[0], "y", 1) == 1 && read(p[0], buf, 1) == 1 && buf[0] == 'y');
    check("close-on-exec off", n == 1 && fcntl(fds[0], F_GETFD) == 0);
    if (n == 1)
        close(fds[0]);
    check("then the pipe is closed", pipe_eof(p[0]));
    close(p[0]);

    /* two sends, read apart */
    check("pipes", pipe(p) == 0 && pipe(q) == 0);
    check("send a", send_fds(sv[0], "aa", 2, &p[1], 1) == 2);
    check("send b", send_fds(sv[0], "bbb", 3, &q[1], 1) == 3);
    close(p[1]);
    close(q[1]);
    int r = recv_fds(sv[1], buf, sizeof buf, fds, &n, CMSG_SPACE(sizeof(int) * 8), MSG_CMSG_CLOEXEC, 0);
    check("the first stops at the second", r == 2 && n == 1 && !memcmp(buf, "aa", 2));
    check("MSG_CMSG_CLOEXEC", n == 1 && (fcntl(fds[0], F_GETFD) & FD_CLOEXEC));
    if (n == 1)
        close(fds[0]);
    r = recv_fds(sv[1], buf, sizeof buf, fds, &n, CMSG_SPACE(sizeof(int) * 8), 0, 0);
    check("then the second", r == 3 && n == 1 && !memcmp(buf, "bbb", 3));
    if (n == 1)
        close(fds[0]);
    check("both pipes closed", pipe_eof(p[0]) && pipe_eof(q[0]));
    close(p[0]);
    close(q[0]);

    /* a plain read lets them go */
    check("pipe", pipe(p) == 0);
    check("send c", send_fds(sv[0], "c", 1, &p[1], 1) == 1);
    close(p[1]);
    check("read()", read(sv[1], buf, sizeof buf) == 1 && buf[0] == 'c');
    check("dropped by read", pipe_eof(p[0]));
    close(p[0]);

    /* no room: MSG_CTRUNC, and they go */
    check("pipe", pipe(p) == 0);
    check("send d", send_fds(sv[0], "d", 1, &p[1], 1) == 1);
    close(p[1]);
    r = recv_fds(sv[1], buf, sizeof buf, fds, &n, 0, 0, &fl);
    check("no control buffer: MSG_CTRUNC", r == 1 && (fl & MSG_CTRUNC));
    check("dropped for want of room", pipe_eof(p[0]));
    close(p[0]);

    /* in flight when the socket closes */
    check("pipe", pipe(p) == 0);
    check("send e", send_fds(sv[0], "e", 1, &p[1], 1) == 1);
    close(p[1]);
    close(sv[1]);
    close(sv[0]);
    check("let go with the socket", pipe_eof(p[0]));
    close(p[0]);

    /* datagrams: three at once */
    int dv[2], ps[3][2];
    check("dgram socketpair", socketpair(AF_UNIX, SOCK_DGRAM, 0, dv) == 0);
    for (int i = 0; i < 3; i++)
        check("pipe", pipe(ps[i]) == 0);
    int three[3] = { ps[0][1], ps[1][1], ps[2][1] };
    check("send three", send_fds(dv[0], "ddd", 3, three, 3) == 3);
    for (int i = 0; i < 3; i++)
        close(ps[i][1]);
    r = recv_fds(dv[1], buf, sizeof buf, fds, &n, CMSG_SPACE(sizeof(int) * 8), 0, 0);
    check("three came", r == 3 && n == 3);
    for (int i = 0; i < n; i++) {
        char c = (char)('0' + i);
        check("each writes into its pipe", write(fds[i], &c, 1) == 1 && read(ps[i][0], buf, 1) == 1 && buf[0] == c);
        close(fds[i]);
    }
    int badfd = 999;
    errno = 0;
    check("a bad descriptor: EBADF", send_fds(dv[0], "z", 1, &badfd, 1) < 0 && errno == EBADF);
    close(dv[0]);
    close(dv[1]);
    for (int i = 0; i < 3; i++)
        close(ps[i][0]);
    if (!bad)
        printf("scmtest: ok\n");
    return bad;
}

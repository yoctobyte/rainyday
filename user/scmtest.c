/* Rainyday: descriptors passed over AF_UNIX sockets (SCM_RIGHTS). A pipe's
   write end sent with a byte arrives as a new descriptor that writes into
   the same pipe; two sends with their own descriptors are read apart (a
   read stops where the next one's bytes begin); descriptors a plain
   read() passes, ones that do not fit the control buffer (MSG_CTRUNC),
   and ones still in flight when the socket closes are all let go (the
   pipe sees end of file); datagrams carry several; MSG_CMSG_CLOEXEC sets
   close-on-exec; a bad descriptor fails the send with EBADF.
   Ticket 0027: sockets sent over themselves (one in its own queue, two in
   each other's, a datagram one, a listener in its unaccepted connection's
   queue), then closed, are freed: their names leave /proc/net/unix; and
   as a user (uid 1000 when root) with RLIMIT_NOFILE 16, descriptors in
   flight stop at ETOOMANYREFS, go again once received, and 200 such
   cycles one after another never reach the limit. Prints "scmtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <grp.h>
#include <fcntl.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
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

/* ---- cycles (ticket 0027) ---- */

static void bind_abstract(int s, const char *tag, int i)
{
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    int n = snprintf(a.sun_path + 1, sizeof a.sun_path - 1, "scmcyc%d-%s%d", (int)getpid(), tag, i);
    check("bind an abstract name", bind(s, (void *)&a, (socklen_t)(2 + 1 + n)) == 0);
}

static void connect_abstract(int s, const char *tag, int i)
{
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    int n = snprintf(a.sun_path + 1, sizeof a.sun_path - 1, "scmcyc%d-%s%d", (int)getpid(), tag, i);
    check("connect by an abstract name", connect(s, (void *)&a, (socklen_t)(2 + 1 + n)) == 0);
}

/* how many of our cycle sockets /proc/net/unix still shows */
static int cycle_sockets(void)
{
    char want[32], line[512];
    snprintf(want, sizeof want, "@scmcyc%d-", (int)getpid());
    FILE *f = fopen("/proc/net/unix", "r");
    if (!f)
        return -1;
    int n = 0;
    while (fgets(line, sizeof line, f))
        if (strstr(line, want))
            n++;
    fclose(f);
    return n;
}

static void nap(void)
{
    struct timespec ts = { 0, 10 * 1000 * 1000 };
    nanosleep(&ts, 0);
}

/* the kinds of cycle, k times each; all closed after */
static void make_cycles(int k)
{
    for (int i = 0; i < k; i++) {
        int sv[2];
        /* one socket in its own queue */
        check("socketpair", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        bind_abstract(sv[0], "self", i);
        check("send a over b (into a's own queue)", send_fds(sv[1], "s", 1, &sv[0], 1) == 1);
        close(sv[0]);
        close(sv[1]);
        /* two in each other's */
        check("socketpair", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        bind_abstract(sv[0], "a", i);
        bind_abstract(sv[1], "b", i);
        check("send a over a", send_fds(sv[0], "a", 1, &sv[0], 1) == 1);
        check("send b over b", send_fds(sv[1], "b", 1, &sv[1], 1) == 1);
        close(sv[0]);
        close(sv[1]);
        /* a datagram socket in its own queue */
        check("dgram socketpair", socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == 0);
        bind_abstract(sv[0], "dg", i);
        check("send a datagram socket to itself", send_fds(sv[1], "d", 1, &sv[0], 1) == 1);
        close(sv[0]);
        close(sv[1]);
        /* a listener in the queue of its own connection, never accepted */
        int l = socket(AF_UNIX, SOCK_STREAM, 0), c = socket(AF_UNIX, SOCK_STREAM, 0);
        bind_abstract(l, "lis", i);
        check("listen", listen(l, 4) == 0);
        connect_abstract(c, "lis", i);
        check("send the listener to its connection", send_fds(c, "l", 1, &l, 1) == 1);
        close(l);
        close(c);
    }
}

static void cycles(void)
{
    if (cycle_sockets() < 0) {
        printf("scmtest: cycles: skipped (no /proc/net/unix)\n");
        return;
    }
    make_cycles(20);
    /* (Linux collects after a release, on a worker: given a moment) */
    int left = -1;
    for (int t = 0; t < 200 && left != 0; t++) {
        int sv[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0) {
            close(sv[0]);
            close(sv[1]);
        }
        left = cycle_sockets();
        if (left)
            nap();
    }
    if (left != 0)
        printf("scmtest: %d cycle sockets left\n", left);
    check("sockets sent over themselves are freed", left == 0);
}

/* a send of one descriptor, again for a while when the limit is met
   (Linux collects cycles on a worker) */
static int send_one_retry(int s, int fd)
{
    for (int t = 0; t < 200; t++) {
        if (send_fds(s, "c", 1, &fd, 1) == 1)
            return 1;
        if (errno != ETOOMANYREFS)
            return 0;
        nap();
    }
    return 0;
}

static int limits_child(void)
{
    if (getuid() == 0 && (setgid(1000) || setuid(1000)))
        return 90;
    struct rlimit rl = { 16, 16 };
    check("RLIMIT_NOFILE 16", setrlimit(RLIMIT_NOFILE, &rl) == 0);
    int sv[2], p[2];
    check("socketpair", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    check("pipe", pipe(p) == 0);
    int sent = 0, r = 0;
    while (sent < 100 && (r = send_fds(sv[0], "x", 1, &p[1], 1)) == 1)
        sent++;
    if (r == 1 || errno != ETOOMANYREFS)
        printf("scmtest: %d sent, then errno %d\n", sent, errno);
    check("descriptors in flight stop at ETOOMANYREFS", r < 0 && errno == ETOOMANYREFS && sent >= 15 && sent <= 20);
    /* received (and closed), they no longer count */
    char buf[8];
    int fds[8], n, got = 0;
    for (int i = 0; i < sent; i++)
        if (recv_fds(sv[1], buf, 1, fds, &n, CMSG_SPACE(sizeof(int) * 8), MSG_DONTWAIT, 0) == 1 && n == 1) {
            close(fds[0]);
            got++;
        }
    check("each came", got == sent);
    check("then a send goes again", send_fds(sv[0], "y", 1, &p[1], 1) == 1);
    close(sv[0]);
    close(sv[1]);
    close(p[0]);
    close(p[1]);
    /* cycles, one after another, do not use the limit up */
    int ok = 1;
    for (int i = 0; i < 200 && ok; i++) {
        int c[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, c) < 0) {
            ok = 0;
            break;
        }
        ok = send_one_retry(c[1], c[0]);
        close(c[0]);
        close(c[1]);
    }
    check("200 cycles within RLIMIT_NOFILE 16", ok);
    fflush(stdout);
    return bad;
}

static void limits(void)
{
    fflush(stdout);
    pid_t c = fork();
    if (c == 0)
        _exit(limits_child());
    int st;
    check("the limits child", waitpid(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

/* a datagram socket connected to its peer takes datagrams from that peer
   only (Linux's unix_may_send): a third socket sending to its name gets
   EPERM (the second audit) */
static void may_send(void)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX }, b = { .sun_family = AF_UNIX };
    memcpy(a.sun_path, "\0scm-a", 6);
    memcpy(b.sun_path, "\0scm-b", 6);
    socklen_t len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 6);
    int sa = socket(AF_UNIX, SOCK_DGRAM, 0), sb = socket(AF_UNIX, SOCK_DGRAM, 0), sc = socket(AF_UNIX, SOCK_DGRAM, 0);
    check("may_send: bind", bind(sa, (struct sockaddr *)&a, len) == 0 && bind(sb, (struct sockaddr *)&b, len) == 0);
    check("may_send: connect", connect(sb, (struct sockaddr *)&a, len) == 0 && connect(sa, (struct sockaddr *)&b, len) == 0);
    check("may_send: from its peer", send(sa, "p", 1, 0) == 1);
    check("may_send: not from a third", sendto(sc, "x", 1, 0, (struct sockaddr *)&b, len) == -1 && errno == EPERM);
    char c[4];
    check("may_send: what came", recv(sb, c, sizeof c, MSG_DONTWAIT) == 1 && c[0] == 'p' &&
          recv(sb, c, sizeof c, MSG_DONTWAIT) == -1);
    close(sa);
    close(sb);
    close(sc);
}

/* a stream's SCM_CREDENTIALS are its bytes' writer's, a read stopping
   where the writer changes (as Linux; were the connection's for all: the
   second audit's low list) */
static pid_t read_cred(int fd, char *b, int n, int *got)
{
    char cb[CMSG_SPACE(sizeof(struct ucred))];
    struct iovec io = { b, (size_t)n };
    struct msghdr m = { .msg_iov = &io, .msg_iovlen = 1, .msg_control = cb, .msg_controllen = sizeof cb };
    *got = (int)recvmsg(fd, &m, 0);
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    if (*got <= 0 || !c || c->cmsg_type != SCM_CREDENTIALS)
        return -1;
    struct ucred u;
    memcpy(&u, CMSG_DATA(c), sizeof u);
    return u.pid;
}

static void stream_creds(void)
{
    int sv[2], one = 1;
    check("stream_creds: pair", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0 &&
          setsockopt(sv[0], SOL_SOCKET, SO_PASSCRED, &one, sizeof one) == 0);
    check("stream_creds: ours", write(sv[1], "abc", 3) == 3);
    pid_t c = fork();
    if (c == 0)
        _exit(write(sv[1], "xyz", 3) == 3 ? 0 : 1);
    waitpid(c, 0, 0);
    char b[16];
    int n;
    pid_t who = read_cred(sv[0], b, sizeof b, &n);
    check("stream_creds: the first writer's bytes", n == 3 && who == getpid() && !memcmp(b, "abc", 3));
    who = read_cred(sv[0], b, sizeof b, &n);
    check("stream_creds: the second's, with its pid", n == 3 && who == c && !memcmp(b, "xyz", 3));
    close(sv[0]);
    close(sv[1]);
}

/* SCM_CREDENTIALS said by the sender: another's pid with the capability
   (systemd-notify's: the receiver was told the sender's own), EPERM
   without, ESRCH for a pid nobody has; datagrams and streams */
static int send_cred(int fd, pid_t pid, uid_t uid, gid_t gid, int type)
{
    char cb[CMSG_SPACE(sizeof(struct ucred))];
    memset(cb, 0, sizeof cb);
    struct iovec io = { "m", 1 };
    struct msghdr m = { .msg_iov = &io, .msg_iovlen = 1, .msg_control = cb, .msg_controllen = sizeof cb };
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    struct ucred u = { pid, uid, gid };
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = type;
    c->cmsg_len = CMSG_LEN(sizeof u);
    memcpy(CMSG_DATA(c), &u, sizeof u);
    return sendmsg(fd, &m, 0) == 1 ? 0 : errno;
}

static void said_creds(int type)
{
    int sv[2], one = 1, n, st;
    char b[4];
    check("said_creds: pair", socketpair(AF_UNIX, type, 0, sv) == 0 &&
          setsockopt(sv[0], SOL_SOCKET, SO_PASSCRED, &one, sizeof one) == 0);
    check("said_creds: our own", send_cred(sv[1], getpid(), getuid(), getgid(), SCM_CREDENTIALS) == 0 &&
          read_cred(sv[0], b, 1, &n) == getpid());
    check("said_creds: pid 1's", send_cred(sv[1], 1, 0, 0, SCM_CREDENTIALS) == 0 && read_cred(sv[0], b, 1, &n) == 1);
    check("said_creds: nobody's pid: ESRCH", send_cred(sv[1], 4000000, 0, 0, SCM_CREDENTIALS) == ESRCH);
    check("said_creds: another control message: EINVAL", send_cred(sv[1], getpid(), 0, 0, 77) == EINVAL);
    pid_t k = fork();
    if (k == 0) {
        if (setgid(1000) || setuid(1000))
            _exit(9);
        _exit((send_cred(sv[1], 1, 1000, 1000, SCM_CREDENTIALS) != EPERM) |
              (send_cred(sv[1], getpid(), 0, 1000, SCM_CREDENTIALS) != EPERM) << 1 |
              (send_cred(sv[1], getpid(), 1000, 0, SCM_CREDENTIALS) != EPERM) << 2 |
              (send_cred(sv[1], getpid(), 1000, 1000, SCM_CREDENTIALS) != 0) << 3);
    }
    waitpid(k, &st, 0);
    check("said_creds: not root: its own ids alone", st == 0);
    check("said_creds: only that one came", read_cred(sv[0], b, 1, &n) == k && recv(sv[0], b, 1, MSG_DONTWAIT) == -1);
    close(sv[0]);
    close(sv[1]);
}

/* one byte from a new process (a writer change each), not waiting: 0 ok */
static int write_from_child(int fd)
{
    pid_t c = fork();
    if (c == 0)
        _exit(send(fd, "w", 1, MSG_DONTWAIT) == 1 ? 0 : 1);
    int st;
    waitpid(c, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1;
}

/* writer marks are kept only for a SO_PASSCRED reader (without it, nobody
   reads them: 32 writer changes stalled every writer for good); with it,
   poll says not writable while they are full, as send would wait (that
   part is Rainyday's: Linux has no such limit) */
static void stream_marks(void)
{
    int sv[2], one = 1, ok = 1;
    check("stream_marks: pair", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    for (int i = 0; i < 40 && ok; i++)
        ok = write_from_child(sv[1]) == 0;
    check("stream_marks: 40 writers to a reader without SO_PASSCRED", ok);
    close(sv[0]);
    close(sv[1]);
    check("stream_marks: pair 2", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0 &&
          setsockopt(sv[0], SOL_SOCKET, SO_PASSCRED, &one, sizeof one) == 0);
    int sent = 0;
    for (int i = 0; i < 40 && write_from_child(sv[1]) == 0; i++)
        sent++;
    struct pollfd pf = { sv[1], POLLOUT, 0 };
    int r = poll(&pf, 1, 0);
    check("stream_marks: the marks full, poll not writable", sent >= 1 && sent < 40 && r == 0);
    char b[64];
    int got = 0;
    while (got < sent) {
        long k = recv(sv[0], b, sizeof b, MSG_DONTWAIT);
        if (k <= 0)
            break;
        got += (int)k;
    }
    pf.revents = 0;
    check("stream_marks: read, writable again", got == sent && poll(&pf, 1, 0) == 1 && (pf.revents & POLLOUT));
    close(sv[0]);
    close(sv[1]);
}

/* a read that brings descriptors ends where the send that carried them
   ends, as Linux's (dbus-broker gives them to the message holding the
   read's last byte: read on into the next message, they went to that one,
   and it disconnected gnome-shell for "fewer file descriptors than its
   header declared"); the plain data before them is a read of its own */
static void stream_fd_ends(void)
{
    int sv[2], p[2];
    check("stream_fd_ends: pair", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0 && pipe(p) == 0);
    check("stream_fd_ends: sends", write(sv[0], "plain", 5) == 5 &&
          send_fds(sv[0], "withfd1234", 10, &p[0], 1) == 10 && write(sv[0], "next message", 12) == 12);
    /* (Linux reads the plain bytes and the send with it together; Rainyday
       stops before the send too: either way it ends with it) */
    char b[100];
    int fds[8], n, fl, total = 0, got = 0, at = -1;
    while (total < 27) {
        int r = recv_fds(sv[1], b, sizeof b, fds, &n, CMSG_SPACE(sizeof(int) * 8), MSG_DONTWAIT, &fl);
        if (r <= 0)
            break;
        total += r;
        if (n) {
            got += n;
            at = total;
            for (int i = 0; i < n; i++)
                close(fds[i]);
        }
    }
    check("stream_fd_ends: all read, one descriptor", total == 27 && got == 1);
    check("stream_fd_ends: the read with it ends with its send", at == 15);
    close(sv[0]);
    close(sv[1]);
    close(p[0]);
    close(p[1]);
}

/* bind with only the family: an abstract name of 5 hex digits (Linux's
   autobind), connectable; a second autobind keeps it */
static void autobind(void)
{
    int l = socket(AF_UNIX, SOCK_STREAM, 0), c = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    check("autobind", bind(l, (struct sockaddr *)&a, sizeof(sa_family_t)) == 0);
    struct sockaddr_un got;
    socklen_t gl = sizeof got;
    check("autobind: its name", getsockname(l, (struct sockaddr *)&got, &gl) == 0 && gl == 8 && got.sun_path[0] == 0);
    check("autobind: listen, connect", listen(l, 1) == 0 && connect(c, (struct sockaddr *)&got, gl) == 0);
    struct sockaddr_un again;
    socklen_t al = sizeof again;
    check("autobind again: kept its name", bind(l, (struct sockaddr *)&a, sizeof(sa_family_t)) == 0 &&
          getsockname(l, (struct sockaddr *)&again, &al) == 0 && al == gl && memcmp(&again, &got, gl) == 0);
    close(l);
    close(c);
}

/* SO_PEERGROUPS: the peer's supplementary groups when it connected (a
   pair: ours), ERANGE with the length wanted for too little room */
static void peergroups(void)
{
    pid_t c = fork();
    if (c == 0) {
        if (geteuid() == 0) {
            gid_t g[3] = { 7, 8, 9 };
            if (setgroups(3, g) < 0)
                _exit(1);
        }
        gid_t mine[64];
        int n = getgroups(64, mine);
        int sv[2];
        if (n < 0 || socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
            _exit(2);
        gid_t got[64];
        socklen_t l = sizeof got;
        if (getsockopt(sv[0], SOL_SOCKET, SO_PEERGROUPS, got, &l) < 0)
            _exit(3);
        if (l != (socklen_t)(n * sizeof(gid_t)) || memcmp(got, mine, l) != 0)
            _exit(4);
        if (n > 0) {
            l = 0;
            if (getsockopt(sv[0], SOL_SOCKET, SO_PEERGROUPS, got, &l) == 0 || errno != ERANGE ||
                l != (socklen_t)(n * sizeof(gid_t)))
                _exit(5);
        }
        /* a listener's: the server's, seen by the client */
        int ls = socket(AF_UNIX, SOCK_STREAM, 0), cl = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un a;
        memset(&a, 0, sizeof a);
        a.sun_family = AF_UNIX;
        socklen_t al = sizeof(sa_family_t);
        if (bind(ls, (struct sockaddr *)&a, al) < 0 || listen(ls, 1) < 0)
            _exit(6);
        al = sizeof a;
        getsockname(ls, (struct sockaddr *)&a, &al);
        if (connect(cl, (struct sockaddr *)&a, al) < 0)
            _exit(7);
        l = sizeof got;
        if (getsockopt(cl, SOL_SOCKET, SO_PEERGROUPS, got, &l) < 0 || l != (socklen_t)(n * sizeof(gid_t)))
            _exit(8);
        _exit(0);
    }
    int st;
    waitpid(c, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st))
        printf("scmtest: peergroups step %d\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    check("SO_PEERGROUPS", WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

/* a datagram gathered from many buffers (systemd-coredump's record), up to
   1024 of them; one of 100000 bytes whole or not at all */
static void many_buffers(void)
{
    static char big[100000], in[100001];
    struct iovec v[1025];
    struct msghdr m = { .msg_iov = v };
    int p[2];
    for (int i = 0; i < 1025; i++)
        v[i] = (struct iovec){ &"0123456789"[i % 10], 1 };
    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, p) < 0) {
        printf("scmtest: FAIL socketpair\n");
        bad = 1;
        return;
    }
    m.msg_iovlen = 200;
    long r = sendmsg(p[0], &m, 0), g = recv(p[1], in, sizeof in, MSG_DONTWAIT);
    if (r != 200 || g != 200 || in[199] != '9')
        printf("scmtest: FAIL 200 buffers: %ld sent, %ld got (errno %d)\n", r, g, errno), bad = 1;
    m.msg_iovlen = 1025;
    r = sendmsg(p[0], &m, 0);
    if (r != -1 || errno != EMSGSIZE)
        printf("scmtest: FAIL 1025 buffers: %ld (errno %d)\n", r, errno), bad = 1;
    v[0] = (struct iovec){ big, sizeof big };
    m.msg_iovlen = 1;
    r = sendmsg(p[0], &m, MSG_DONTWAIT);
    int e = errno;
    g = recv(p[1], in, sizeof in, MSG_DONTWAIT);
    if (!(r == (long)sizeof big && g == r) && !(r == -1 && e == EMSGSIZE && g == -1))
        printf("scmtest: FAIL 100000 bytes: %ld sent (errno %d), %ld got\n", r, e, g), bad = 1;
    close(p[0]);
    close(p[1]);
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
    {
        /* a peek takes copies of the descriptors, the message staying (as
           Linux: systemd's executor peeks its namespace's descriptor) */
        int sp[2], pp[2], got[8], n = 0;
        char c;
        check("peek: pair", socketpair(AF_UNIX, SOCK_DGRAM, 0, sp) == 0 && pipe(pp) == 0);
        check("peek: send", send_fds(sp[0], "p", 1, &pp[1], 1) == 1);
        check("peek: peeked", recv_fds(sp[1], &c, 1, got, &n, sizeof(char[CMSG_SPACE(sizeof(int) * 8)]),
                                       MSG_PEEK, 0) == 1 && n == 1);
        int a = n ? got[0] : -1;
        n = 0;
        check("peek: then taken", recv_fds(sp[1], &c, 1, got, &n, sizeof(char[CMSG_SPACE(sizeof(int) * 8)]),
                                           0, 0) == 1 && n == 1 && got[0] != a);
        check("peek: the copy works", a >= 0 && write(a, "x", 1) == 1 && read(pp[0], &c, 1) == 1 && c == 'x');
        if (a >= 0)
            close(a);
        if (n)
            close(got[0]);
        close(sp[0]);
        close(sp[1]);
        close(pp[0]);
        close(pp[1]);
    }
    cycles();
    limits();
    may_send();
    stream_creds();
    said_creds(SOCK_STREAM);
    said_creds(SOCK_DGRAM);
    stream_marks();
    stream_fd_ends();
    autobind();
    peergroups();
    many_buffers();
    if (!bad)
        printf("scmtest: ok\n");
    return bad;
}

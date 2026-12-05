/* Rainyday: a unix stream listener's queue. listen(SOMAXCONN) holds 333
   connections not yet accepted (sd-varlink's overload test: the server
   sees them all, closes the one past its limit, and that client must see
   the hangup; at a queue of 128 the rest were EAGAIN). A connection
   accepted and closed: its client sees EPOLLHUP, a read 0 (or, with bytes
   it sent unread, ECONNRESET), a write EPIPE. Runs on Linux the same.
   Prints "unixqtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define N 333

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("unixqtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    struct sockaddr_un a = { AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "/tmp/unixq.%d", getpid());
    int l = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    check("listen", l >= 0 && bind(l, (void *)&a, sizeof a) == 0 && listen(l, SOMAXCONN) == 0);
    static int c[N + 1];
    int made = 0;
    for (int i = 0; i <= N; i++) {
        c[i] = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
        if (c[i] >= 0 && connect(c[i], (void *)&a, sizeof a) == 0)
            made++;
    }
    check("334 connections queued", made == N + 1);
    for (int i = 0; i < N; i++)
        check("sent before accept", write(c[i], "x", 1) == 1);

    /* the last one, accepted and closed: its client sees the hangup */
    int ep = epoll_create1(0);
    struct epoll_event ev = { .events = EPOLLIN, .data.fd = c[N] };
    check("epoll", ep >= 0 && epoll_ctl(ep, EPOLL_CTL_ADD, c[N], &ev) == 0);
    int got = 0;
    for (int i = 0; i <= N; i++) {
        int s = accept4(l, 0, 0, SOCK_NONBLOCK);
        if (s >= 0)
            got++;
        close(s);
    }
    check("all accepted", got == N + 1);
    struct epoll_event e = { 0 };
    check("EPOLLHUP", epoll_wait(ep, &e, 1, 1000) == 1 && (e.events & EPOLLHUP));
    char b[4];
    check("a read: 0", read(c[N], b, sizeof b) == 0);
    errno = 0;
    check("a write: EPIPE", write(c[N], "x", 1) == -1 && errno == EPIPE);
    errno = 0;
    long r = read(c[0], b, sizeof b);
    check("sent unread: a read 0 or ECONNRESET", r == 0 || (r == -1 && errno == ECONNRESET));
    for (int i = 0; i <= N; i++)
        close(c[i]);
    close(l);
    unlink(a.sun_path);
    /* an abstract name (autobind): a second client finds the listener,
       not the first one's queued end (which shows the same name); the
       listener closed, the name is free though that end lives on */
    int al = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un aa = { AF_UNIX }, got_a;
    socklen_t gl = sizeof got_a;
    check("autobind", bind(al, (void *)&aa, sizeof(sa_family_t)) == 0 && listen(al, 8) == 0 &&
                      getsockname(al, (void *)&got_a, &gl) == 0 && gl > sizeof(sa_family_t));
    int k1 = socket(AF_UNIX, SOCK_STREAM, 0), k2 = socket(AF_UNIX, SOCK_STREAM, 0);
    check("abstract: 1st connect", connect(k1, (void *)&got_a, gl) == 0);
    check("abstract: 2nd connect", connect(k2, (void *)&got_a, gl) == 0);
    int acc = accept(al, 0, 0);
    check("accepted", acc >= 0);
    close(al);
    int again = socket(AF_UNIX, SOCK_STREAM, 0);
    check("the name free again", bind(again, (void *)&got_a, gl) == 0);
    close(again), close(acc), close(k1), close(k2);

    if (!bad)
        printf("unixqtest: ok\n");
    return bad;
}

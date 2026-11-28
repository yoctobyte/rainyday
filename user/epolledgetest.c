/* Rainyday: edge-triggered epoll on a socket (ticket 0070). dbus-broker
   watches each connection with EPOLLIN | EPOLLOUT | EPOLLET; a socket is
   nearly always writable, and EPOLLOUT told on every wait made it spin.
   An edge is a rise, or a new one after the program took all there was
   (read to EAGAIN) or filled the buffer up (write to EAGAIN). */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("epolledgetest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static uint32_t wait0(int ep)
{
    struct epoll_event e;
    int n = epoll_wait(ep, &e, 1, 0);
    return n == 1 ? e.events : 0;
}

int main(void)
{
    int sp[2], ep = epoll_create1(0);
    check("pair", socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, sp) == 0);
    struct epoll_event e = { .events = EPOLLIN | EPOLLOUT | EPOLLET, .data.u32 = 7 };
    check("add", epoll_ctl(ep, EPOLL_CTL_ADD, sp[0], &e) == 0);
    check("writable told", wait0(ep) == EPOLLOUT);
    check("told once", wait0(ep) == 0);
    check("peer writes", write(sp[1], "abcd", 4) == 4);
    check("readable told", wait0(ep) & EPOLLIN);
    check("once", wait0(ep) == 0);
    char b[4096];
    check("part read", read(sp[0], b, 2) == 2);
    check("no news", wait0(ep) == 0);
    check("rest", read(sp[0], b, sizeof b) == 2 && read(sp[0], b, sizeof b) == -1 && errno == EAGAIN);
    check("peer writes again", write(sp[1], "ef", 2) == 2);
    check("readable again", wait0(ep) & EPOLLIN);
    /* fill it up: no EPOLLOUT until the peer takes some */
    memset(b, 'x', sizeof b);
    int k = 0;
    while (write(sp[0], b, sizeof b) > 0 && k < 10000)
        k++;
    check("full", errno == EAGAIN);
    check("full: nothing", (wait0(ep) & EPOLLOUT) == 0);
    while (read(sp[1], b, sizeof b) > 0)
        ;
    check("drained: writable", wait0(ep) & EPOLLOUT);
    /* level-triggered: told on every wait */
    struct epoll_event l = { .events = EPOLLOUT, .data.u32 = 8 };
    int ep2 = epoll_create1(0);
    check("level add", epoll_ctl(ep2, EPOLL_CTL_ADD, sp[1], &l) == 0);
    check("level", wait0(ep2) == EPOLLOUT && wait0(ep2) == EPOLLOUT);
    if (!bad)
        printf("epolledgetest: ok\n");
    return bad;
}

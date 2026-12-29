/* Rainyday: what the socket calls answer where there is nothing to do: a
   TCP socket never connected, listening or refused; shutdown's how;
   socketpair's and socket's arguments (LTP's sendto01, sendmsg01,
   shutdown02, socketpair01). Each errno is Linux 6.18's, run there too.
   Prints "sockerrtest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>

static int bad, pipes;
static void on_pipe(int s) { (void)s; pipes++; }

/* r and errno as e (0: no error), and so many SIGPIPEs since the last */
static void want(const char *what, long r, int e, int sig)
{
    int got = r < 0 ? errno : 0;
    if (got != e || pipes != sig) {
        printf("sockerrtest: FAIL %s: errno %d, %d SIGPIPE; wanted %d, %d\n", what, got, pipes, e, sig);
        bad = 1;
    }
    pipes = 0;
}

/* a thread sleeps in accept, or in recv on a UDP socket: shutdown wakes it */
static int woke;
static void *accepts(void *p) { woke = accept(*(int *)p, 0, 0) < 0 ? errno : 0; return 0; }
static void *hears(void *p) { char c; woke = recv(*(int *)p, &c, 1, 0) < 0 ? errno : 0; return 0; }
static void wakes(const char *what, int s, void *(*f)(void *), int answer, int e)
{
    pthread_t t;
    woke = -1;
    pthread_create(&t, 0, f, &s);
    usleep(50000);
    want(what, shutdown(s, SHUT_RDWR), answer, 0);
    pthread_join(t, 0);
    if (woke != e) {
        printf("sockerrtest: FAIL %s: it woke with %d, wanted %d\n", what, woke, e);
        bad = 1;
    }
}

/* threads read, write and connect one socket whose connects are refused
   each time: what one sleeps on is freed under it by the next connect.
   (Any errno is right; the kernel stays up) */
static struct sockaddr_in none;
static volatile int stop;
static void *busy(void *p)
{
    int *s = p, me = s[1];
    char c = 0;
    while (!stop)
        if (me == 0)
            (void)!recv(s[0], &c, 1, 0);
        else if (me == 1)
            (void)!send(s[0], &c, 1, MSG_NOSIGNAL);
        else
            (void)!connect(s[0], (void *)&none, sizeof none);
    return 0;
}
static void refused(void)
{
    pthread_t t[6];
    int a[6][2], s = socket(AF_INET, SOCK_STREAM, 0);
    for (int i = 0; i < 6; i++) {
        a[i][0] = s, a[i][1] = i % 3;
        pthread_create(&t[i], 0, busy, a[i]);
    }
    usleep(700000);
    stop = 1;
    for (int i = 0; i < 6; i++)
        pthread_join(t[i], 0);
    close(s);
    pipes = 0;
}

/* how many of six connects a listener told `backlog` has room for, nobody accepting */
static int room(int family, int backlog)
{
    struct sockaddr_un un = { .sun_family = AF_UNIX, .sun_path = "/tmp/sockerr.s" };
    struct sockaddr_in in = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    struct sockaddr *at = family == AF_UNIX ? (void *)&un : (void *)&in;
    socklen_t n = family == AF_UNIX ? sizeof un : sizeof in;
    int c[6], took = 0, l = socket(family, SOCK_STREAM, 0);
    unlink(un.sun_path);
    if (bind(l, at, n) || listen(l, backlog) || getsockname(l, at, &n))
        return -1;
    n = family == AF_UNIX ? sizeof un : sizeof in;
    for (int i = 0; i < 6; i++) {
        c[i] = socket(family, SOCK_STREAM | SOCK_NONBLOCK, 0);
        struct pollfd p = { c[i], POLLOUT, 0 };
        took += connect(c[i], at, n) == 0 || (errno == EINPROGRESS && poll(&p, 1, 150) == 1 && !(p.revents & POLLERR));
    }
    for (int i = 0; i < 6; i++)
        close(c[i]);
    close(l);
    unlink(un.sun_path);
    return took;
}

/* a connect and a datagram to no host's address (0.0.0.0, ::, as a server's
   getsockname gives it) go to ourselves: from where the peer's are seen */
static void anyhost(int f, int type, const char *from, const char *peer)
{
    struct sockaddr_storage a, b;
    memset(&a, 0, sizeof a);
    a.ss_family = (sa_family_t)f;
    b = a;
    socklen_t n = f == AF_INET6 ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in), k = n;
    int l = socket(f, type, 0), c = socket(f, type, 0);
    char w[80], t[64] = "";
    snprintf(w, sizeof w, "to %s, %s, from %s", f == AF_INET6 ? "::" : "0.0.0.0", type == SOCK_STREAM ? "TCP" : "UDP", from ? from : "any");
    if (from) {
        inet_pton(f, from, f == AF_INET6 ? (void *)&((struct sockaddr_in6 *)&b)->sin6_addr
                                         : (void *)&((struct sockaddr_in *)&b)->sin_addr);
        want(w, bind(c, (void *)&b, n), 0, 0);
    }
    want(w, bind(l, (void *)&a, n) || (type == SOCK_STREAM && listen(l, 1)) || getsockname(l, (void *)&a, &k), 0, 0);
    if (type == SOCK_DGRAM) {           /* sendto, then sendmsg, neither connected */
        struct iovec v = { "x", 1 };
        struct msghdr m = { .msg_name = &a, .msg_namelen = n, .msg_iov = &v, .msg_iovlen = 1 };
        char x;
        want(w, sendto(c, "x", 1, 0, (void *)&a, n), 0, 0);
        want(w, recv(l, &x, 1, MSG_DONTWAIT), 0, 0);
        want(w, sendmsg(c, &m, 0), 0, 0);
        want(w, recv(l, &x, 1, MSG_DONTWAIT), 0, 0);
    }
    want(w, connect(c, (void *)&a, n), 0, 0);
    k = sizeof b;
    want(w, getpeername(c, (void *)&b, &k), 0, 0);
    inet_ntop(f, f == AF_INET6 ? (void *)&((struct sockaddr_in6 *)&b)->sin6_addr : (void *)&((struct sockaddr_in *)&b)->sin_addr,
              t, sizeof t);
    if (strcmp(t, peer)) {
        printf("sockerrtest: FAIL %s: the peer is %s, wanted %s\n", w, t, peer);
        bad = 1;
    }
    close(c);
    close(l);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    signal(SIGPIPE, on_pipe);
    struct ifreq ifr = { .ifr_name = "lo" };
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    if (ioctl(u, SIOCGIFFLAGS, &ifr) == 0 && !(ifr.ifr_flags & IFF_UP)) {
        ifr.ifr_flags |= IFF_UP;
        ioctl(u, SIOCSIFFLAGS, &ifr);
    }
    wakes("UDP: a sleeping reader", u, hears, ENOTCONN, 0);
    close(u);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    char b[4] = "abc";
    struct iovec v = { b, 3 };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
    int p[2], *volatile nowhere = (int *)8;
    for (int six = 0; six < 2; six++) {
        int s = socket(six ? AF_INET6 : AF_INET, SOCK_STREAM, 0);
        want("write, not connected", write(s, b, 3), EPIPE, 1);
        want("send, not connected", send(s, b, 3, 0), EPIPE, 1);
        want("send, MSG_NOSIGNAL", send(s, b, 3, MSG_NOSIGNAL), EPIPE, 0);
        want("sendmsg, not connected", sendmsg(s, &m, 0), EPIPE, 1);
        want("send, MSG_DONTWAIT", send(s, b, 3, MSG_DONTWAIT), EPIPE, 1);
        want("send of nothing", send(s, b, 0, 0), EPIPE, 1);
        want("recv, not connected", recv(s, b, 3, 0), ENOTCONN, 0);
        want("recv, MSG_DONTWAIT", recv(s, b, 3, MSG_DONTWAIT), ENOTCONN, 0);
        want("shutdown, how -1", shutdown(s, -1), EINVAL, 0);
        want("shutdown, how 3", shutdown(s, 3), EINVAL, 0);
        want("shutdown RD, not connected", shutdown(s, SHUT_RD), ENOTCONN, 0);
        want("shutdown WR, not connected", shutdown(s, SHUT_WR), ENOTCONN, 0);
        want("shutdown RDWR, not connected", shutdown(s, SHUT_RDWR), ENOTCONN, 0);
        want("... and then the end to read", recv(s, b, 3, MSG_DONTWAIT), 0, 0);
        close(s);
        s = socket(six ? AF_INET6 : AF_INET, SOCK_DGRAM, 0);
        want("UDP: shutdown, not connected", shutdown(s, SHUT_RDWR), ENOTCONN, 0);
        want("UDP: send, not connected", send(s, b, 3, 0), EDESTADDRREQ, 0);
        want("UDP: how 3", shutdown(s, 3), EINVAL, 0);
        close(s);
    }
    int l = socket(AF_INET, SOCK_STREAM, 0);
    socklen_t al = sizeof a;
    want("listen", bind(l, (void *)&a, al) || listen(l, 1) || getsockname(l, (void *)&a, &al), 0, 0);
    want("send, listening", send(l, b, 3, 0), EPIPE, 1);
    want("recv, listening", recv(l, b, 3, 0), ENOTCONN, 0);
    want("shutdown WR, listening", shutdown(l, SHUT_WR), 0, 0);
    int s = socket(AF_INET, SOCK_STREAM, 0);
    want("still listening", connect(s, (void *)&a, sizeof a), 0, 0);
    want("shutdown WR", shutdown(s, SHUT_WR), 0, 0);
    want("... again", shutdown(s, SHUT_WR), 0, 0);
    want("send after it", send(s, b, 3, 0), EPIPE, 1);
    close(s);
    want("a connection made and taken", connect(s = socket(AF_INET, SOCK_STREAM, 0), (void *)&a, sizeof a), 0, 0);
    close(accept(l, 0, 0));
    close(accept(l, 0, 0));
    close(s);
    wakes("shutdown, a sleeping accept", l, accepts, 0, EINVAL);
    want("accept after it", accept(l, 0, 0), EINVAL, 0);
    s = socket(AF_INET, SOCK_STREAM, 0);
    want("no longer listening", connect(s, (void *)&a, sizeof a), ECONNREFUSED, 0);
    want("send, refused", send(s, b, 3, 0), EPIPE, 1);
    want("recv, refused", recv(s, b, 3, MSG_DONTWAIT), ENOTCONN, 0);
    want("shutdown, refused", shutdown(s, SHUT_RDWR), ENOTCONN, 0);
    close(s);
    want("listening again", listen(l, 1) || getsockname(l, (void *)&a, &al), 0, 0);     /* (Linux: another port, it was not bound to one by number) */
    want("connected again", connect(s = socket(AF_INET, SOCK_STREAM, 0), (void *)&a, sizeof a), 0, 0);
    close(s);
    close(l);
    static const int rooms[][2] = { { 0, 1 }, { 1, 2 }, { 3, 4 }, { -1, 6 } };
    for (unsigned i = 0; i < 4; i++)
        for (int un = 0; un < 2; un++) {
            int took = room(un ? AF_UNIX : AF_INET, rooms[i][0]);
            if (took != rooms[i][1]) {
                printf("sockerrtest: FAIL %s, a backlog of %d: %d connections, wanted %d\n", un ? "UNIX" : "TCP", rooms[i][0],
                       took, rooms[i][1]);
                bad = 1;
            }
        }
    none = a;
    refused();
    s = socket(AF_INET, SOCK_DGRAM, 0);
    want("UDP: shutdown, connected", connect(s, (void *)&a, sizeof a) || shutdown(s, SHUT_RDWR), 0, 0);
    close(s);
    want("netlink: shutdown", shutdown(s = socket(AF_NETLINK, SOCK_RAW, 0), 2), EOPNOTSUPP, 0);
    close(s);
    want("UNIX: send, not connected", send(s = socket(AF_UNIX, SOCK_STREAM, 0), b, 3, 0), ENOTCONN, 0);
    want("UNIX: shutdown, not connected", shutdown(s, SHUT_RDWR), 0, 0);
    want("UNIX: how 3", shutdown(s, 3), EINVAL, 0);
    close(s);

    /* socketpair, as LTP's socketpair01, and socket the same */
    static const struct { int d, t, p, e, one; const char *what; } c[] = {
        { 0, SOCK_STREAM, 0, EAFNOSUPPORT, EAFNOSUPPORT, "domain 0" },
        { 75, SOCK_DGRAM, 0, EAFNOSUPPORT, EAFNOSUPPORT, "domain 75" },
        { AF_INET, 75, 0, EINVAL, EINVAL, "type 75" },
        { AF_UNIX, 75, 0, EINVAL, EINVAL, "UNIX, type 75" },
        { AF_UNIX, 0, 0, ESOCKTNOSUPPORT, ESOCKTNOSUPPORT, "UNIX, type 0" },
        { AF_UNIX, SOCK_RAW, 0, 0, 0, "UNIX, SOCK_RAW" },
        { AF_UNIX, SOCK_STREAM, 1, 0, 0, "UNIX, protocol 1" },
        { AF_NETLINK, SOCK_STREAM, 0, ESOCKTNOSUPPORT, ESOCKTNOSUPPORT, "netlink, a stream" },
        { AF_UNIX, SOCK_STREAM, 6, EPROTONOSUPPORT, EPROTONOSUPPORT, "UNIX, protocol 6" },
        { AF_INET, SOCK_DGRAM, 17, EOPNOTSUPP, 0, "UDP" },
        { AF_INET, SOCK_DGRAM, 6, EPROTONOSUPPORT, EPROTONOSUPPORT, "UDP as TCP" },
        { AF_INET, SOCK_STREAM, 6, EOPNOTSUPP, 0, "TCP" },
        { AF_INET, SOCK_STREAM, 1, EPROTONOSUPPORT, EPROTONOSUPPORT, "a stream of ICMP" },
        { AF_INET, 0, 0, ESOCKTNOSUPPORT, ESOCKTNOSUPPORT, "INET, type 0" },
        { AF_INET6, SOCK_STREAM, 0, EOPNOTSUPP, 0, "TCP over IPv6" },
        { AF_INET, SOCK_STREAM | 0x100, 0, EINVAL, EINVAL, "an unknown flag" },
    };
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        char w[60];
        snprintf(w, sizeof w, "socketpair: %s", c[i].what);
        p[0] = p[1] = -1;
        want(w, socketpair(c[i].d, c[i].t, c[i].p, p), c[i].e, 0);
        close(p[0]);
        close(p[1]);
        snprintf(w, sizeof w, "socket: %s", c[i].what);
        int f = socket(c[i].d, c[i].t, c[i].p);
        want(w, f, c[i].one, 0);
        close(f);
    }
    for (int k = 0; k < 2; k++) {
        int ty = k ? SOCK_DGRAM : SOCK_STREAM;
        anyhost(AF_INET, ty, 0, "127.0.0.1");
        anyhost(AF_INET, ty, "127.0.0.5", "127.0.0.5");
        anyhost(AF_INET6, ty, 0, "::1");
        anyhost(AF_INET6, ty, "::1", "::1");
        anyhost(AF_INET6, ty, "::ffff:127.0.0.1", "::ffff:127.0.0.1");
    }
    /* urgent data, and lengths of an address that are none */
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t tl = sizeof to;
    char o[4] = "abc";
    struct iovec ov = { o, 3 };
    struct msghdr om = { .msg_iov = &ov, .msg_iovlen = 1, .msg_name = &to, .msg_namelen = sizeof to };
    int d = socket(AF_INET, SOCK_DGRAM, 0), lo = socket(AF_INET, SOCK_STREAM, 0), k = socket(AF_INET, SOCK_STREAM, 0);
    want("UDP: bound", bind(d, (void *)&to, tl) || getsockname(d, (void *)&to, &tl), 0, 0);
    want("UDP: sendto MSG_OOB", sendto(d, o, 3, MSG_OOB, (void *)&to, sizeof to), EOPNOTSUPP, 0);
    want("UDP: sendmsg MSG_OOB", sendmsg(d, &om, MSG_OOB), EOPNOTSUPP, 0);
    want("UDP: recv MSG_OOB", recv(d, o, 3, MSG_OOB | MSG_DONTWAIT), EAGAIN, 0);
    want("UDP: address of -1 bytes", sendto(d, o, 3, 0, (void *)&to, (socklen_t)-1), EINVAL, 0);
    want("UDP: address of 129 bytes", sendto(d, o, 3, 0, (void *)&to, 129), EINVAL, 0);
    om.msg_namelen = (socklen_t)-1;
    want("UDP: sendmsg, address of -1 bytes", sendmsg(d, &om, 0), EINVAL, 0);
    want("UDP: recvmsg, address of -1 bytes", recvmsg(d, &om, MSG_DONTWAIT), EINVAL, 0);
    om.msg_namelen = 1000;
    want("UDP: sendmsg, address of 1000 bytes", sendmsg(d, &om, 0), 0, 0);
    close(d);
    to.sin_port = 0;
    want("TCP: connected", bind(lo, (void *)&to, tl) || listen(lo, 1) || getsockname(lo, (void *)&to, &tl) ||
         connect(k, (void *)&to, tl), 0, 0);
    int g = accept(lo, 0, 0);
    want("TCP: address of -1 bytes", sendto(k, o, 3, 0, (void *)&to, (socklen_t)-1), EINVAL, 0);
    want("TCP: recv MSG_OOB, none there", recv(g, o, 3, MSG_OOB), EINVAL, 0);
    if (send(k, "u", 1, MSG_OOB) == 1) {        /* told as urgent, or refused: never sent as if it were not */
        usleep(50000);
        want("TCP: urgent data", recv(g, o, 1, MSG_OOB) == 1 && o[0] == 'u' ? 0 : -1, 0, 0);
    } else {
        want("TCP: urgent data refused", -1, EOPNOTSUPP, 0);
    }
    close(g), close(k), close(lo);
    want("UNIX: a pair", socketpair(AF_UNIX, SOCK_STREAM, 0, p), 0, 0);
    want("UNIX: recv MSG_OOB, none there", recv(p[0], o, 3, MSG_OOB | MSG_DONTWAIT), EINVAL, 0);
    close(p[0]), close(p[1]);
    want("socketpair: nowhere to put them", socketpair(AF_UNIX, SOCK_STREAM, 0, nowhere), EFAULT, 0);
    if (!bad)
        printf("sockerrtest: ok\n");
    return bad;
}

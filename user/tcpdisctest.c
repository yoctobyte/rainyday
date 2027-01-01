/* Rainyday: a TCP socket's connect to AF_UNSPEC (0164), in each state: what
   it had is reset and gone, it may connect or listen anew, and keeps only
   what bind gave it. IPv4 and IPv6. The same on Linux 6.18; 7.3 refuses
   the parts that listen after a connection, or connect after that.
   "tcpdisctest: ok". */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad, v6;
static void is(const char *what, long got, long want)
{
    if (got != want) {
        printf("tcpdisctest: FAIL IPv%d: %s: %ld, not %ld\n", v6 ? 6 : 4, what, got, want);
        bad = 1;
    }
}
#define E(c) (errno = 0, (c) < 0 ? -errno : 0)   /* 0, or -errno */

static struct sockaddr_storage at(int port)
{
    struct sockaddr_storage u;
    memset(&u, 0, sizeof u);
    if (v6)
        *(struct sockaddr_in6 *)&u = (struct sockaddr_in6){ .sin6_family = AF_INET6, .sin6_port = htons((unsigned short)port),
                                                            .sin6_addr = IN6ADDR_LOOPBACK_INIT };
    else
        *(struct sockaddr_in *)&u = (struct sockaddr_in){ .sin_family = AF_INET, .sin_port = htons((unsigned short)port),
                                                          .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    return u;
}
#define SIZE (v6 ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in))

static int off(int s)
{
    struct sockaddr_storage u;
    memset(&u, 0, sizeof u);
    return E(connect(s, (void *)&u, sizeof(struct sockaddr)));
}
static int conn(int s, int port) { struct sockaddr_storage a = at(port); return E(connect(s, (void *)&a, SIZE)); }
static int fresh(void) { return socket(v6 ? AF_INET6 : AF_INET, SOCK_STREAM, 0); }
static int listener(int port)
{
    struct sockaddr_storage a = at(port);
    int l = fresh(), on = 1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    is("bind", E(bind(l, (void *)&a, SIZE)), 0);
    is("listen", E(listen(l, 5)), 0);
    return l;
}
static int so_error(int s) { int e = -1; socklen_t n = sizeof e; getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &n); return e; }
static int polled(int s) { struct pollfd p = { s, POLLIN | POLLOUT, 0 }; poll(&p, 1, 0); return p.revents; }
static int name(int s, int *any)        /* its port; any: no address */
{
    struct sockaddr_storage u;
    socklen_t n = sizeof u;
    static const struct in6_addr none;
    if (getsockname(s, (void *)&u, &n))
        return -errno;
    *any = v6 ? !memcmp(&((struct sockaddr_in6 *)&u)->sin6_addr, &none, 16) : !((struct sockaddr_in *)&u)->sin_addr.s_addr;
    return ntohs(v6 ? ((struct sockaddr_in6 *)&u)->sin6_port : ((struct sockaddr_in *)&u)->sin_port);
}
static int peer(int s) { struct sockaddr_storage u; socklen_t n = sizeof u; return E(getpeername(s, (void *)&u, &n)); }

/* it works: to port l, a byte each way */
static void talks(const char *what, int s, int l, int port)
{
    char b = 0;
    is(what, conn(s, port), 0);
    int c = accept(l, 0, 0);
    is(what, send(s, "a", 1, MSG_NOSIGNAL), 1);
    is(what, recv(c, &b, 1, 0) == 1 && b == 'a', 1);
    is(what, send(c, "b", 1, MSG_NOSIGNAL), 1);
    is(what, recv(s, &b, 1, 0) == 1 && b == 'b', 1);
    close(c);
}

static void run(void)
{
    char b[100];
    int l = listener(7701), any = 0, s = fresh(), c;
    is("a new one", off(s), 0);
    is("a new one: no error", so_error(s), 0);

    /* connected, with data unread both ways */
    is("connect", conn(s, 7701), 0);
    c = accept(l, 0, 0);
    is("send", send(c, "xyz", 3, 0), 3);
    is("connected", off(s), 0);
    is("its poll", polled(s), POLLOUT | POLLERR | POLLHUP);
    is("its error", so_error(s), ECONNRESET);
    is("its error, once", so_error(s), 0);
    is("its poll then", polled(s), POLLOUT | POLLHUP);
    is("its read", E(recv(s, b, 9, 0)), -ENOTCONN);
    is("its write", E(send(s, b, 9, MSG_NOSIGNAL)), -EPIPE);
    is("its shutdown", E(shutdown(s, SHUT_RDWR)), -ENOTCONN);
    is("its peer", peer(s), -ENOTCONN);
    name(s, &any);                      /* (its port: given back; Linux still shows it) */
    is("its address", any, 1);
    is("off twice", off(s), 0);          /* (that shutdown holds else, for the next connection too) */
    is("the other's read", E(recv(c, b, 9, 0)), -ECONNRESET);
    close(c);
    talks("again", s, l, 7701);

    /* its error not asked for: the next connect does not tell it */
    is("the second", off(s), 0);
    talks("once more", s, l, 7701);

    /* shut for writing, and the other side closed */
    is("shutdown", E(shutdown(s, SHUT_WR)), 0);
    is("shut", off(s), 0);
    talks("after a shutdown", s, l, 7701);
    close(s);

    /* the port and address bind gave it stay */
    s = fresh();
    struct sockaddr_storage a = at(7702);
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    is("bind", E(bind(s, (void *)&a, SIZE)), 0);
    talks("bound", s, l, 7701);
    is("bound: off", off(s), 0);
    is("bound: its port", name(s, &any), 7702);
    is("bound: its address", any, 0);
    talks("bound, again", s, l, 7701);

    /* and it may listen */
    is("bound: off", off(s), 0);
    is("bound: its error", so_error(s), ECONNRESET);
    if (E(listen(s, 5)) == -EINVAL) {   /* (Linux 7.3) */
        printf("tcpdisctest: (no listening after a connection here)\n");
        goto reader;
    }
    c = fresh();
    talks("to it", c, s, 7702);
    close(c);
    c = fresh();
    is("one not accepted", conn(c, 7702), 0);
    is("listening: off", off(s), 0);
    is("listening: its error", so_error(s), 0);
    is("the one not accepted", E(recv(c, b, 9, 0)), -ECONNRESET);
    close(c);
    c = fresh();
    is("nobody listens", conn(c, 7702), -ECONNREFUSED);
    close(c);
    talks("no more listening", s, l, 7701);

reader:
    close(s);
    /* a reader asleep */
    s = fresh();
    is("connect", conn(s, 7701), 0);
    c = accept(l, 0, 0);
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        alarm(5);
        long r = recv(s, b, 9, 0);
        _exit(r < 0 ? errno : 200 + (int)r);
    }
    usleep(200000);
    is("a reader asleep", off(s), 0);
    int st = -1;
    waitpid(p, &st, 0);
    is("the reader", WIFEXITED(st) ? WEXITSTATUS(st) : -1, EPIPE);
    is("... and the error", so_error(s), ECONNRESET);
    close(c);
    talks("after a reader", s, l, 7701);
    close(s);

    /* on its way: nobody answers the SYN (a full queue) */
    int q = fresh(), f[20], n = 0;
    a = at(7703);
    setsockopt(q, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    bind(q, (void *)&a, SIZE);
    listen(q, 0);
    s = -1;
    while (n < 20) {
        s = f[n++] = fresh();
        fcntl(s, F_SETFL, O_NONBLOCK);
        conn(s, 7703);
        usleep(20000);
        if (!(polled(s) & POLLOUT))
            break;
    }
    is("on its way", conn(s, 7703), -EALREADY);
    is("on its way: off", off(s), 0);
    is("on its way: its poll", polled(s), POLLOUT | POLLERR | POLLHUP);
    is("on its way: its error", so_error(s), ECONNRESET);
    fcntl(s, F_SETFL, 0);
    talks("elsewhere", s, l, 7701);
    while (n)
        close(f[--n]);
    close(q);
    close(l);
}

int main(void)
{
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "lo");
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (ioctl(s, SIOCGIFFLAGS, &r) == 0 && !(r.ifr_flags & IFF_UP)) {
        r.ifr_flags |= IFF_UP;
        ioctl(s, SIOCSIFFLAGS, &r);
    }
    close(s);
    signal(SIGPIPE, SIG_IGN);
    for (v6 = 0; v6 < 2; v6++)
        run();
    if (!bad)
        printf("tcpdisctest: ok\n");
    return bad;
}

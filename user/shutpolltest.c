/* shutpolltest: what poll, epoll, read and write say of a socket shut down,
   by its own program or by its peer, or never connected: TCP, UNIX
   (stream, seqpacket) and UDP. And a signal with the data: the data.
   EPOLLRDHUP was missing after one's own shutdown (LTP's epoll_wait05),
   POLLHUP after both directions, POLLOUT after SHUT_WR (a writer waited
   for ever for its EPIPE); a read of a UNIX stream never connected said
   "end of file" (LTP's splice07); a UDP socket sent on after SHUT_WR.
   "shutpolltest: ok". The same on Linux. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define IN  POLLIN
#define OUT POLLOUT
#define HUP POLLHUP
#define ERR POLLERR
#define RDH POLLRDHUP

static int bad;

static void sees(const char *what, int fd, int want)
{
    struct pollfd p = { fd, IN | OUT | RDH, 0 };
    struct epoll_event e = { .events = EPOLLIN | EPOLLOUT | EPOLLRDHUP }, got = { 0 };
    poll(&p, 1, 0);
    int ep = epoll_create1(0);
    epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e);
    epoll_wait(ep, &got, 1, 0);
    close(ep);
    if (p.revents != want || (int)got.events != want) {
        printf("shutpolltest: FAIL %s: poll %#x, epoll %#x, not %#x\n", what, p.revents, (int)got.events, want);
        bad = 1;
    }
}

static void gives(const char *what, long r, long want, int err)
{
    int e = errno;
    if (r != want || (r < 0 && e != err)) {
        printf("shutpolltest: FAIL %s: %ld errno %d, not %ld errno %d\n", what, r, e, want, err);
        bad = 1;
    }
}

static struct sockaddr_in lo(int port)
{
    return (struct sockaddr_in){ .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
}

static void tcp_pair(int port, int *fd)
{
    int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in at = lo(port);
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    bind(l, (struct sockaddr *)&at, sizeof at);
    listen(l, 4);
    fd[0] = socket(AF_INET, SOCK_STREAM, 0);
    gives("tcp connect", connect(fd[0], (struct sockaddr *)&at, sizeof at), 0, 0);
    fd[1] = accept(l, 0, 0);
    close(l);
}

static void tcp(void)
{
    int f[2];
    char c;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    sees("tcp, never connected", s, OUT | HUP);
    struct sockaddr_in none = lo(7390);
    gives("tcp refused", connect(s, (struct sockaddr *)&none, sizeof none), -1, ECONNREFUSED);
    sees("tcp, refused", s, OUT | HUP);
    close(s);
    s = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    connect(s, (struct sockaddr *)&none, sizeof none);
    usleep(20000);
    sees("tcp, refused, not waited for", s, IN | OUT | HUP | ERR | RDH);
    close(s);

    tcp_pair(7371, f);
    sees("tcp, connected", f[0], OUT);
    shutdown(f[0], SHUT_RD);
    sees("tcp, own SHUT_RD", f[0], IN | OUT | RDH);
    sees("tcp, its peer", f[1], OUT);
    gives("tcp read after SHUT_RD", read(f[0], &c, 1), 0, 0);
    shutdown(f[0], SHUT_WR);
    sees("tcp, both", f[0], IN | OUT | HUP | RDH);
    usleep(50000);
    sees("tcp, its peer then", f[1], IN | OUT | RDH);
    close(f[0]), close(f[1]);

    tcp_pair(7372, f);
    shutdown(f[0], SHUT_WR);
    sees("tcp, own SHUT_WR", f[0], OUT);
    gives("tcp write after SHUT_WR", write(f[0], "x", 1), -1, EPIPE);
    usleep(50000);
    sees("tcp, the peer's SHUT_WR", f[1], IN | OUT | RDH);
    shutdown(f[1], SHUT_WR);
    usleep(50000);
    sees("tcp, each its SHUT_WR, the first", f[0], IN | OUT | HUP | RDH);
    sees("tcp, each its SHUT_WR, the second", f[1], IN | OUT | HUP | RDH);
    close(f[0]), close(f[1]);

    tcp_pair(7373, f);
    struct linger now = { 1, 0 };
    setsockopt(f[1], SOL_SOCKET, SO_LINGER, &now, sizeof now);
    close(f[1]);
    usleep(50000);
    sees("tcp, reset", f[0], IN | OUT | HUP | ERR | RDH);
    close(f[0]);
}

static void un(int type, const char *name)
{
    int f[2];
    char c, t[80];
#define T(x) (snprintf(t, sizeof t, "%s, %s", name, x), t)
    int s = socket(AF_UNIX, type, 0), p[2], stream = type == SOCK_STREAM;
    sees(T("never connected"), s, OUT | HUP);
    gives(T("read, never connected"), read(s, &c, 1), -1, stream ? EINVAL : ENOTCONN);
    gives(T("recv MSG_DONTWAIT, never connected"), recv(s, &c, 1, MSG_DONTWAIT), -1, stream ? EINVAL : ENOTCONN);
    if (pipe(p) == 0 && stream)
        gives(T("splice, never connected"), splice(s, 0, p[1], 0, 1, 0), -1, EINVAL);
    close(p[0]), close(p[1]);
    shutdown(s, SHUT_RD);
    gives(T("read, never connected, shut"), read(s, &c, 1), -1, stream ? EINVAL : ENOTCONN);
    close(s);
    s = socket(AF_UNIX, type, 0);
    struct sockaddr_un_ { sa_family_t f; char p[16]; } at = { AF_UNIX, "\0shutpoll" };
    bind(s, (struct sockaddr *)&at, sizeof at);
    listen(s, 1);
    sees(T("listening"), s, 0);
    gives(T("read, listening"), read(s, &c, 1), -1, stream ? EINVAL : ENOTCONN);
    gives(T("connect of a listener"), connect(s, (struct sockaddr *)&at, sizeof at), -1, EINVAL);
    shutdown(s, SHUT_RD);
    sees(T("listening, SHUT_RD"), s, IN | RDH);
    gives(T("accept, shut"), accept(s, 0, 0), -1, EINVAL);
    int k = socket(AF_UNIX, type, 0);
    gives(T("connect to it"), connect(k, (struct sockaddr *)&at, sizeof at), -1, ECONNREFUSED);
    close(k);
    close(s);

    s = socket(AF_UNIX, type, 0);
    gives(T("listen without a name"), listen(s, 1), -1, EINVAL);
    close(s);
    socketpair(AF_UNIX, type, 0, f);
    gives(T("listen, connected"), listen(f[0], 1), -1, EINVAL);
    sees(T("connected"), f[0], OUT);
    shutdown(f[0], SHUT_RD);
    sees(T("own SHUT_RD"), f[0], IN | OUT | RDH);
    sees(T("the peer's SHUT_RD"), f[1], OUT);
    gives(T("write to a peer shut"), write(f[1], "x", 1), -1, EPIPE);
    gives(T("read after SHUT_RD"), read(f[0], &c, 1), 0, 0);
    shutdown(f[0], SHUT_WR);
    sees(T("both"), f[0], IN | OUT | HUP | RDH);
    sees(T("the peer's both"), f[1], IN | OUT | HUP | RDH);
    close(f[0]), close(f[1]);

    socketpair(AF_UNIX, type, 0, f);
    shutdown(f[0], SHUT_WR);
    sees(T("own SHUT_WR"), f[0], OUT);
    sees(T("the peer's SHUT_WR"), f[1], IN | OUT | RDH);
    close(f[0]);
    sees(T("the peer gone"), f[1], IN | OUT | HUP | RDH);
    gives(T("read, the peer gone"), read(f[1], &c, 1), 0, 0);
    close(f[1]);
}

static void undgram(void)
{
    int f[2];
    socketpair(AF_UNIX, SOCK_DGRAM, 0, f);
    shutdown(f[0], SHUT_WR);
    sees("unix datagram, own SHUT_WR", f[0], OUT);
    sees("unix datagram, the peer's", f[1], OUT);
    gives("unix datagram, write after SHUT_WR", write(f[0], "x", 1), -1, EPIPE);
    shutdown(f[0], SHUT_RD);
    sees("unix datagram, both", f[0], IN | OUT | HUP | RDH);
    close(f[0]), close(f[1]);
}

static void udp(void)
{
    int a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in at = lo(7374), bt = lo(7375);
    char c;
    bind(a, (struct sockaddr *)&at, sizeof at);
    bind(b, (struct sockaddr *)&bt, sizeof bt);
    gives("udp shutdown, not connected", shutdown(b, SHUT_WR), -1, ENOTCONN);
    gives("udp sendto after it", sendto(b, "x", 1, 0, (struct sockaddr *)&at, sizeof at), -1, EPIPE);
    close(b);
    b = socket(AF_INET, SOCK_DGRAM, 0);
    bind(b, (struct sockaddr *)&bt, sizeof bt);
    connect(a, (struct sockaddr *)&bt, sizeof bt);
    connect(b, (struct sockaddr *)&at, sizeof at);
    sees("udp", a, OUT);
    shutdown(a, SHUT_RD);
    sees("udp, own SHUT_RD", a, IN | OUT | RDH);
    gives("udp read after SHUT_RD", read(a, &c, 1), 0, 0);
    gives("udp, sent to it", write(b, "y", 1), 1, 0);
    usleep(20000);
    gives("udp read, sent after SHUT_RD", read(a, &c, 1), 1, 0);
    shutdown(a, SHUT_WR);
    sees("udp, both", a, IN | OUT | HUP | RDH);
    gives("udp write after SHUT_WR", write(a, "x", 1), -1, EPIPE);
    close(a), close(b);
}

/* ---- woken by it ---- */

static int wfd, wev, wgot;

static void *waiter(void *x)
{
    (void)x;
    struct pollfd p = { wfd, (short)wev, 0 };
    int n = poll(&p, 1, 3000);
    wgot = n == 1 ? p.revents : -1;
    return 0;
}

static void woken(const char *what, int fd, int ev, int how, int want)
{
    pthread_t t;
    wfd = fd, wev = ev, wgot = 0;
    pthread_create(&t, 0, waiter, 0);
    usleep(50000);
    shutdown(fd, how);
    pthread_join(t, 0);
    if (wgot != want) {
        printf("shutpolltest: FAIL %s: woken with %#x, not %#x\n", what, wgot, want);
        bad = 1;
    }
}

static void *accepter(void *x)
{
    wgot = accept(*(int *)x, 0, 0) < 0 ? errno : 0;
    return 0;
}

static void accept_off(void)
{
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct { sa_family_t f; char p[16]; } at = { AF_UNIX, "\0shutacc" };
    bind(s, (struct sockaddr *)&at, sizeof at);
    listen(s, 1);
    pthread_t t;
    wgot = -1;
    pthread_create(&t, 0, accepter, &s);
    usleep(50000);
    shutdown(s, SHUT_RDWR);
    usleep(200000);
    if (wgot != EINVAL) {               /* (not joined: it may sleep on) */
        printf("shutpolltest: FAIL unix accept, shut meanwhile: errno %d\n", wgot);
        bad = 1;
    } else {
        pthread_join(t, 0);
    }
    close(s);
}

/* ---- a connect called off ---- */

static int cerr;

static void *connecter(void *x)
{
    struct sockaddr_in at = lo(7376);
    cerr = connect(*(int *)x, (struct sockaddr *)&at, sizeof at) < 0 ? errno : 0;
    return 0;
}

static void called_off(void)
{
    int l = socket(AF_INET, SOCK_STREAM, 0), f[8], i;
    struct sockaddr_in at = lo(7376);
    bind(l, (struct sockaddr *)&at, sizeof at);
    listen(l, 0);
    for (i = 0; i < 4; i++) {           /* (the queue full: the next SYN goes unanswered) */
        f[i] = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
        connect(f[i], (struct sockaddr *)&at, sizeof at);
    }
    usleep(50000);
    sees("tcp, connecting", f[3], 0);
    int s = socket(AF_INET, SOCK_STREAM, 0);
    pthread_t t;
    pthread_create(&t, 0, connecter, &s);
    usleep(100000);
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    gives("shutdown while connecting", shutdown(s, SHUT_RDWR), 0, 0);
    pthread_join(t, 0);
    clock_gettime(CLOCK_MONOTONIC, &b);
    if (cerr != ECONNRESET || b.tv_sec - a.tv_sec > 1) {
        printf("shutpolltest: FAIL a connect called off: errno %d after %ld s\n", cerr, (long)(b.tv_sec - a.tv_sec));
        bad = 1;
    }
    close(s);
    for (i = 0; i < 4; i++)
        close(f[i]);
    close(l);
}

/* ---- a signal with the data ---- */

static void on(int sig) { (void)sig; }

/* the sender writes and signals in one go: the reader may see EINTR only
   with nothing there */
static void both(const char *what, int *f)
{
    struct sigaction sa = { .sa_handler = on };
    sigaction(SIGUSR1, &sa, 0);
    int eintr = 0;
    pid_t me = getpid(), k = fork();
    if (k == 0) {
        cpu_set_t c0;
        CPU_ZERO(&c0);
    CPU_SET(0, &c0);
        sched_setaffinity(0, sizeof c0, &c0);
        for (int i = 0; i < 100; i++) {
            usleep(3000);
            if (write(f[1], "x", 1) != 1)
                _exit(1);
            kill(me, SIGUSR1);
        }
        _exit(0);
    }
    cpu_set_t c0, old;
    sched_getaffinity(0, sizeof old, &old);
    CPU_ZERO(&c0);
    CPU_SET(0, &c0);
    sched_setaffinity(0, sizeof c0, &c0);       /* (on the sender's CPU: it runs on, and both are there when we wake) */
    for (int got = 0; got < 100;) {
        char c;
        long r = read(f[0], &c, 1);
        int there = 0;
        if (r == 1) {
            got++;
        } else if (r < 0 && errno == EINTR) {
            ioctl(f[0], FIONREAD, &there);
            eintr += there > 0;
        } else {
            break;
        }
    }
    sched_setaffinity(0, sizeof old, &old);
    int st;
    while (waitpid(k, &st, 0) < 0 && errno == EINTR)
        ;
    printf("shutpolltest: %s: %d of 100 reads EINTR with the data there\n", what, eintr);
    if (eintr > 10)
        bad = 1;
    close(f[0]), close(f[1]);
}

int main(void)
{
    int f[2];
    signal(SIGPIPE, SIG_IGN);
    struct ifreq ifr = { .ifr_name = "lo" };
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    ioctl(s, SIOCGIFFLAGS, &ifr);
    ifr.ifr_flags |= IFF_UP;
    ioctl(s, SIOCSIFFLAGS, &ifr);
    close(s);
    tcp();
    un(SOCK_STREAM, "unix stream");
    un(SOCK_SEQPACKET, "unix seqpacket");
    undgram();
    udp();
    tcp_pair(7377, f);
    woken("tcp, a poll for RDHUP", f[0], RDH, SHUT_RD, RDH);
    close(f[0]), close(f[1]);
    socketpair(AF_UNIX, SOCK_STREAM, 0, f);
    woken("unix, a poll for RDHUP", f[0], RDH, SHUT_RD, RDH);
    close(f[0]), close(f[1]);
    f[0] = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in at = lo(7378);
    connect(f[0], (struct sockaddr *)&at, sizeof at);
    woken("udp, a poll for IN", f[0], IN, SHUT_RD, IN);
    close(f[0]);
    accept_off();
    called_off();
    tcp_pair(7379, f);
    both("tcp", f);
    socketpair(AF_UNIX, SOCK_DGRAM, 0, f);
    both("unix datagram", f);
    printf("shutpolltest: %s\n", bad ? "FAILED" : "ok");
    return bad;
}

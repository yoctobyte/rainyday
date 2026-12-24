/* Rainyday: SO_RCVTIMEO and SO_SNDTIMEO: each socket call that would wait
   for ever gives up after them: recv on UDP, TCP, UNIX streams and
   datagrams and netlink, accept, send into a full buffer, a UNIX connect
   to a full queue (EAGAIN); set back to 0 it waits. The values read back;
   bad ones refused. A signal: with a timeout EINTR even under SA_RESTART,
   without one the call goes on. (iputils' ping waits so between its
   packets, and hung.) Runs on Linux the same. Prints "socktimeotest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <net/if.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int bad;
static double t0;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
#define CHECK(c, what) do { if (!(c)) { int e_ = errno; printf("socktimeotest: FAIL %s (errno %d, %.0f ms)\n", what, e_, now() - t0); fflush(stdout); bad = 1; } } while (0)
/* call says -1 with the errno e, 100 ms or more after its start, and soon after that */
#define GIVES_UP(call, e, what) do { t0 = now(); errno = 0; long r_ = (call); int e2 = errno; double d = now() - t0; errno = e2; \
        CHECK(r_ == -1 && e2 == (e) && d >= 95 && d < 1500, what); alarm(20); } while (0)

static void timeo(int s, int opt, long ms)
{
    struct timeval t = { ms / 1000, ms % 1000 * 1000 };
    CHECK(setsockopt(s, SOL_SOCKET, opt, &t, sizeof t) == 0, "setsockopt");
}

static volatile int hits;
static void hit(int s) { (void)s; hits++; }
static void hung(int s) { (void)s; static const char m[] = "socktimeotest: FAIL a call hangs\n"; if (write(1, m, sizeof m - 1)) { } _exit(1); }

int main(void)
{
    char b[4096] = { 0 };
    signal(SIGALRM, hung);
    alarm(20);
    int c = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq q;
    memset(&q, 0, sizeof q);
    strcpy(q.ifr_name, "lo");
    if (ioctl(c, SIOCGIFFLAGS, &q) == 0 && !(q.ifr_flags & IFF_UP)) {
        q.ifr_flags |= IFF_UP;
        ioctl(c, SIOCSIFFLAGS, &q);
    }
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t n = sizeof a;
    CHECK(bind(c, (void *)&a, n) == 0, "bind");

    struct timeval t = { 9, 9 };
    n = sizeof t;
    CHECK(getsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &t, &n) == 0 && !t.tv_sec && !t.tv_usec && n == sizeof t, "none at first");
    t.tv_sec = 2, t.tv_usec = 500000;
    CHECK(setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t) == 0, "2.5 s");
    memset(&t, 0, sizeof t);
    CHECK(getsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &t, &n) == 0 && t.tv_sec == 2 && t.tv_usec == 500000, "read back");
    CHECK(getsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &t, &n) == 0 && !t.tv_sec && !t.tv_usec, "the other one not");
    t.tv_usec = 1000000;
    CHECK(setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t) == -1 && errno == EDOM, "a second of microseconds: EDOM");
    CHECK(setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &t, 3) == -1 && errno == EINVAL, "too short: EINVAL");

    timeo(c, SO_RCVTIMEO, 100);
    GIVES_UP(recv(c, b, sizeof b, 0), EAGAIN, "recv on UDP");
    struct iovec iv = { b, sizeof b };
    struct msghdr m = { .msg_iov = &iv, .msg_iovlen = 1 };
    GIVES_UP(recvmsg(c, &m, 0), EAGAIN, "recvmsg on UDP");
    GIVES_UP(read(c, b, sizeof b), EAGAIN, "read on UDP");

    int l = socket(AF_INET, SOCK_STREAM, 0);
    a.sin_port = 0, n = sizeof a;
    CHECK(bind(l, (void *)&a, n) == 0 && listen(l, 4) == 0 && getsockname(l, (void *)&a, &n) == 0, "a listener");
    timeo(l, SO_RCVTIMEO, 100);
    GIVES_UP(accept(l, 0, 0), EAGAIN, "accept");
    int d = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(connect(d, (void *)&a, sizeof a) == 0, "connect");
    int s = accept(l, 0, 0);
    timeo(d, SO_RCVTIMEO, 100);
    GIVES_UP(recv(d, b, sizeof b, 0), EAGAIN, "recv on TCP");
    CHECK(send(s, "yes", 3, 0) == 3 && recv(d, b, sizeof b, 0) == 3, "what comes in time is read");
    timeo(d, SO_SNDTIMEO, 100);
    long k = 0;
    while (send(d, b, sizeof b, MSG_DONTWAIT) > 0)
        k++;
    GIVES_UP(send(d, b, sizeof b, 0), EAGAIN, "send on TCP, all full");

    for (int i = 0; i < 2; i++) {
        int p[2];
        socketpair(AF_UNIX, i ? SOCK_DGRAM : SOCK_STREAM, 0, p);
        timeo(p[0], SO_RCVTIMEO, 100), timeo(p[0], SO_SNDTIMEO, 100);
        GIVES_UP(recv(p[0], b, sizeof b, 0), EAGAIN, i ? "recv on a UNIX datagram" : "recv on a UNIX stream");
        while (send(p[0], b, sizeof b, MSG_DONTWAIT) > 0)
            ;
        GIVES_UP(send(p[0], b, sizeof b, 0), EAGAIN, i ? "send on a full UNIX datagram" : "send on a full UNIX stream");
        close(p[0]), close(p[1]);
    }

    struct sockaddr_un un = { .sun_family = AF_UNIX, .sun_path = "\0socktimeotest" };
    int ul = socket(AF_UNIX, SOCK_STREAM, 0), uc = -1;
    CHECK(bind(ul, (void *)&un, sizeof un) == 0 && listen(ul, 1) == 0, "a UNIX listener");
    timeo(ul, SO_RCVTIMEO, 100);
    GIVES_UP(accept(ul, 0, 0), EAGAIN, "accept on UNIX");
    for (int i = 0; i < 8; i++) {
        uc = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
        if (connect(uc, (void *)&un, sizeof un))
            break;
    }
    CHECK(errno == EAGAIN, "a full queue: EAGAIN at once when nonblocking");
    fcntl(uc, F_SETFL, 0);
    timeo(uc, SO_SNDTIMEO, 100);
    GIVES_UP(connect(uc, (void *)&un, sizeof un), EAGAIN, "connect to a full queue");
    timeo(uc, SO_SNDTIMEO, 0);
    pid_t pid = fork();
    if (pid == 0) {
        usleep(200000);
        _exit(accept(ul, 0, 0) < 0);
    }
    t0 = now();
    CHECK(connect(uc, (void *)&un, sizeof un) == 0 && now() - t0 > 100, "without one it waits for room");
    waitpid(pid, 0, 0);

    int nl = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    timeo(nl, SO_RCVTIMEO, 100);
    GIVES_UP(recv(nl, b, sizeof b, 0), EAGAIN, "recv on netlink");

    /* a signal, its handler with SA_RESTART */
    struct sigaction sa = { .sa_handler = hit, .sa_flags = SA_RESTART };
    sigaction(SIGUSR1, &sa, 0);
    for (int timed = 1; timed >= 0; timed--) {
        timeo(c, SO_RCVTIMEO, timed ? 3000 : 0);
        a.sin_port = 0, n = sizeof a;
        getsockname(c, (void *)&a, &n);
        pid = fork();
        if (pid == 0) {
            usleep(100000);
            kill(getppid(), SIGUSR1);
            usleep(150000);
            sendto(c, "late", 4, 0, (void *)&a, sizeof a);
            _exit(0);
        }
        t0 = now();
        ssize_t r = recv(c, b, sizeof b, 0);
        if (timed) {
            CHECK(r == -1 && errno == EINTR && now() - t0 < 230, "a signal, with a timeout: EINTR");
            CHECK(recv(c, b, sizeof b, 0) == 4, "then the datagram");
        } else {
            CHECK(r == 4 && hits == 2, "a signal, without one: the call goes on");
        }
        waitpid(pid, 0, 0);
    }
    if (!bad)
        printf("socktimeotest: ok\n");
    return bad;
}

/* orphantest: the last data of a TCP connection its program has closed.
   1. A peer's reset while we wait for its answer, our side shut down for
      writing (FIN_WAIT_2, or FIN_WAIT_1 with data it never took): read says
      ECONNRESET, once, then the end; poll says POLLERR and POLLHUP. It said
      "end of file": an answer cut short looked whole.
   2. 300 closed connections whose peers take nothing: the next one's last
      data still arrives, whole, and then its end. (Past 256 on any machine
      it was reset.)
   "orphantest: ok". The same on Linux. */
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
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok, long got)
{
    if (!ok) {
        printf("orphantest: FAIL %s (%ld, errno %d)\n", what, got, errno);
        bad = 1;
    }
}

static int pair(int port, int *a, int *b)
{
    int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in at = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    *a = *b = -1;
    if (bind(l, (struct sockaddr *)&at, sizeof at) < 0 || listen(l, 4) < 0)
        return -1;
    *a = socket(AF_INET, SOCK_STREAM, 0);
    if (connect(*a, (struct sockaddr *)&at, sizeof at) < 0)
        return -1;
    *b = accept(l, 0, 0);
    close(l);
    return *b < 0 ? -1 : 0;
}

/* all a socket takes without waiting */
static long fill(int fd)
{
    static char buf[8192];
    long all = 0, n;
    fcntl(fd, F_SETFL, O_NONBLOCK);
    for (int quiet = 0; quiet < 3;) {
        for (size_t i = 0; i < sizeof buf; i++)
            buf[i] = (char)((all + (long)i) * 7 + ((all + (long)i) >> 9));
        if ((n = write(fd, buf, sizeof buf)) > 0) {
            all += n;
            quiet = 0;
        } else {
            quiet++;
            usleep(2000);
        }
    }
    return all;
}

static void reset_case(int port, int data)
{
    int a, b;
    char c;
    struct linger now = { 1, 0 };
    if (pair(port, &a, &b)) {
        check("a connection", 0, port);
        return;
    }
    if (data)
        fill(a);
    fcntl(a, F_SETFL, 0);
    shutdown(a, SHUT_WR);
    usleep(50000);
    setsockopt(b, SOL_SOCKET, SO_LINGER, &now, sizeof now);
    close(b);
    struct pollfd p = { a, POLLIN, 0 };
    int n = poll(&p, 1, 5000);
    check(data ? "FIN_WAIT_1: POLLIN, POLLERR, POLLHUP" : "FIN_WAIT_2: POLLIN, POLLERR, POLLHUP",
          n == 1 && (p.revents & (POLLIN | POLLERR | POLLHUP)) == (POLLIN | POLLERR | POLLHUP), p.revents);
    errno = 0;
    long r = read(a, &c, 1);
    check(data ? "FIN_WAIT_1, reset: ECONNRESET" : "FIN_WAIT_2, reset: ECONNRESET", r < 0 && errno == ECONNRESET, r);
    r = read(a, &c, 1);
    check("... then the end", r == 0, r);
    close(a);
}

int main(void)
{
    enum { N = 300 };
    static int peer[N];
    struct rlimit rl = { 1024, 1024 };
    setrlimit(RLIMIT_NOFILE, &rl);
    signal(SIGPIPE, SIG_IGN);
    struct ifreq ifr = { .ifr_name = "lo" };
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    ioctl(s, SIOCGIFFLAGS, &ifr);
    ifr.ifr_flags |= IFF_UP;
    ioctl(s, SIOCSIFFLAGS, &ifr);
    close(s);
    reset_case(7361, 0);
    reset_case(7362, 1);
    int a, b, made = 0;
    long sent = 0;
    for (; made < N; made++) {
        if (pair(7363, &a, &peer[made]))
            break;
        /* (small buffers: 300 of Linux's are a gigabyte) */
        int small = 4096;
        setsockopt(a, SOL_SOCKET, SO_SNDBUF, &small, sizeof small);
        sent = fill(a);
        if (sent <= 0)
            break;
        close(a);
    }
    check("300 connections closed with data to send", made == N, made);
    check("one more", pair(7364, &a, &b) == 0, 0);
    sent = fill(a);
    close(a);
    usleep(50000);
    long got = 0, n, wrong = 0;
    static char in[65536];
    while ((n = read(b, in, sizeof in)) > 0)
        for (long i = 0; i < n; i++, got++)
            wrong += in[i] != (char)(got * 7 + (got >> 9));
    check("its last data, then its end", n == 0 && got == sent && !wrong, got - sent);
    for (int i = 0; i < made; i++)
        close(peer[i]);
    printf("orphantest: %s\n", bad ? "FAILED" : "ok");
    return bad;
}

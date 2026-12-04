/* Rainyday: closing a TCP connection when a RST for it is already queued
   on the loopback (the second audit's C1). A's peer B closes and, as an
   orphan in FIN_WAIT_2, is gone after 60 s; A, with unread data, writes:
   B's port answers with a RST, queued behind A's segment; then A closes,
   which (unread data) aborts with its own RST. Handled at once, the
   queued RST freed A's connection before close was done with it: a
   double free. Now the kernel lives on, and a new connection works.
   First, 300 closed connections waiting for their peer's FIN do not turn
   a later close into a RST. Takes 62 s. Prints "tcpclosetest: ok". */
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <sys/resource.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("tcpclosetest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int pair(int port, int *a, int *b)
{
    int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in at = { .sin_family = AF_INET, .sin_port = htons(port),
                              .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    if (bind(l, (struct sockaddr *)&at, sizeof at) < 0 || listen(l, 4) < 0)
        return -1;
    *a = socket(AF_INET, SOCK_STREAM, 0);
    if (connect(*a, (struct sockaddr *)&at, sizeof at) < 0)
        return -1;
    *b = accept(l, 0, 0);
    close(l);
    return *b < 0 ? -1 : 0;
}

int main(void)
{
    struct ifreq ifr = { .ifr_name = "lo" };
    int c0 = socket(AF_INET, SOCK_DGRAM, 0);
    ioctl(c0, SIOCGIFFLAGS, &ifr);
    ifr.ifr_flags |= IFF_UP;
    ioctl(c0, SIOCSIFFLAGS, &ifr);
    close(c0);
    /* 300 closed connections waiting for their peer's FIN (FIN_WAIT_2,
       all their data acked): they hold nothing, so a close after them is
       still a FIN, its data delivered (counted, past 256 every close was a
       RST: the review's finding) */
    {
        struct rlimit rl = { 1024, 1024 };
        setrlimit(RLIMIT_NOFILE, &rl);
        int l = socket(AF_INET, SOCK_STREAM, 0), one = 1, srv[300], ok = 1;
        setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        struct sockaddr_in at = { .sin_family = AF_INET, .sin_port = htons(7350),
                                  .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
        ok = bind(l, (struct sockaddr *)&at, sizeof at) == 0 && listen(l, 16) == 0;
        for (int i = 0; ok && i < 300; i++) {
            int c = socket(AF_INET, SOCK_STREAM, 0);
            ok = c >= 0 && connect(c, (struct sockaddr *)&at, sizeof at) == 0 && (srv[i] = accept(l, 0, 0)) >= 0;
            close(c);                   /* (its side first: FIN_WAIT_2, the peer's still open) */
        }
        close(l);
        check("300 connections", ok);
        int x, y;
        char buf[1000], in[1200];
        memset(buf, 'f', sizeof buf);
        check("a connection past them", pair(7351, &x, &y) == 0 && write(x, buf, sizeof buf) == (long)sizeof buf);
        close(x);
        usleep(100000);
        long got = 0, r;
        while ((r = read(y, in + got, sizeof in - (size_t)got)) > 0)
            got += r;
        check("past 300 idle closed connections, a close is a FIN: the data and then the end", got == 1000 && r == 0);
        close(y);
        for (int i = 0; i < 300; i++)
            close(srv[i]);
    }
    int a, b;
    check("connect", pair(7341, &a, &b) == 0);
    check("B writes", write(b, "0123456789", 10) == 10);
    usleep(100000);
    close(b);                           /* B: FIN_WAIT_2, an orphan; A: CLOSE_WAIT, 10 unread */
    sleep(62);                          /* B's connection is gone */
    char big[512];
    memset(big, 'x', sizeof big);
    if (write(a, big, sizeof big) < 0)  /* B's port: a RST, queued */
        printf("tcpclosetest: (write: errno %d)\n", errno);
    close(a);                           /* unread data: abort */
    int c, d;
    check("a new connection after", pair(7342, &c, &d) == 0 && write(c, "hi", 2) == 2);
    char got[4];
    check("its data", read(d, got, sizeof got) == 2);
    if (!bad)
        printf("tcpclosetest: ok\n");
    return bad;
}

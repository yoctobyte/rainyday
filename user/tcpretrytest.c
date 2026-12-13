/* tcpretrytest: a TCP connect refused, then tried again on the same socket
   once the listener is there, succeeds, as on Linux (the socket is back to
   closed after the refusal: systemd's test-resolved-stream reconnects so,
   ticket 0070). Also: after the refusal, getsockopt SO_ERROR is 0 (the
   error was given by connect itself). Passes on Linux. */
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("tcpretrytest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

int main(void)
{
    int c0 = socket(AF_INET, SOCK_DGRAM, 0);   /* loopback up (a bare boot has it down) */
    struct ifreq ifr = { .ifr_name = "lo" };
    if (c0 >= 0 && ioctl(c0, SIOCGIFFLAGS, &ifr) == 0 && !(ifr.ifr_flags & IFF_UP)) {
        ifr.ifr_flags |= IFF_UP;
        ioctl(c0, SIOCSIFFLAGS, &ifr);
    }
    close(c0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    /* a free port: bound once, let go */
    int t = socket(AF_INET, SOCK_STREAM, 0);
    socklen_t al = sizeof a;
    bind(t, (struct sockaddr *)&a, sizeof a);
    getsockname(t, (struct sockaddr *)&a, &al);
    close(t);

    int c = socket(AF_INET, SOCK_STREAM, 0);
    check("refused", connect(c, (struct sockaddr *)&a, sizeof a) == -1 && errno == ECONNREFUSED);
    int e = -1;
    socklen_t el = sizeof e;
    check("SO_ERROR 0 after", getsockopt(c, SOL_SOCKET, SO_ERROR, &e, &el) == 0 && e == 0);
    check("refused again", connect(c, (struct sockaddr *)&a, sizeof a) == -1 && errno == ECONNREFUSED);

    int l = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    check("listener bind", bind(l, (struct sockaddr *)&a, sizeof a) == 0);
    check("listen", listen(l, 1) == 0);
    int ok = connect(c, (struct sockaddr *)&a, sizeof a) == 0;
    check("connect after the refusals", ok);
    if (!ok) {
        printf("tcpretrytest: FAIL\n");
        return 1;
    }
    int s = accept(l, 0, 0);
    check("accept", s >= 0);
    check("data", write(c, "x", 1) == 1);
    char b = 0;
    check("read", read(s, &b, 1) == 1 && b == 'x');
    close(s);
    close(c);
    close(l);
    printf("tcpretrytest: %s\n", bad ? "FAIL" : "ok");
    return bad;
}

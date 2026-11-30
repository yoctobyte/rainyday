/* Rainyday: a send to a peer that is gone. Without MSG_NOSIGNAL: EPIPE and
   SIGPIPE; with it: EPIPE alone (sd-varlink sends so: systemd-userdbd's
   workers had died of the signal). Unix stream, unix datagram (connected,
   the peer closed: ECONNREFUSED or ENOTCONN, never the signal) and TCP on loopback; send, sendto and sendmsg; write()
   on a socket still signals. Runs on Linux the same. Prints "sigpipetest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

static int bad;
static volatile sig_atomic_t pipes;
#define CHECK(c, ...) do { if (!(c)) { printf("sigpipetest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", errno); bad = 1; } } while (0)

static void on_pipe(int s) { (void)s; pipes++; }

/* a socket whose peer is gone */
static int orphan(int kind)
{
    int sv[2];
    if (kind == 2) {                    /* TCP: connected on loopback, the other end closed */
        int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
        socklen_t al = sizeof a;
        setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(l, (void *)&a, sizeof a) < 0 || listen(l, 1) < 0 || getsockname(l, (void *)&a, &al) < 0)
            return -1;
        int c = socket(AF_INET, SOCK_STREAM, 0);
        if (connect(c, (void *)&a, sizeof a) < 0)
            return -1;
        int s = accept(l, 0, 0);
        close(l);
        close(s);
        usleep(100000);                 /* (its FIN, and the RST for what is sent after) */
        send(c, "x", 1, MSG_NOSIGNAL);  /* (the first send after a FIN may still go: this one draws the RST) */
        usleep(100000);
        return c;
    }
    if (socketpair(AF_UNIX, kind ? SOCK_DGRAM : SOCK_STREAM, 0, sv) < 0)
        return -1;
    close(sv[1]);
    return sv[0];
}

static void one(int kind, const char *name)
{
    for (int how = 0; how < 3; how++) {
        int s = orphan(kind);
        if (s < 0) {
            printf("sigpipetest: FAIL %s: no socket (errno %d)\n", name, errno);
            bad = 1;
            return;
        }
        pipes = 0;
        long r;
        struct iovec v = { "hi", 2 };
        struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
        errno = 0;
        r = how == 0 ? send(s, "hi", 2, MSG_NOSIGNAL) : how == 1 ? sendto(s, "hi", 2, MSG_NOSIGNAL, 0, 0)
                                                                : sendmsg(s, &m, MSG_NOSIGNAL);
        int e = errno;
        int dg = kind == 1 && (e == ECONNREFUSED || e == ENOTCONN);  /* (a datagram's: never a signal, as Linux) */
        CHECK(r < 0 && (e == EPIPE || dg) && pipes == 0,
              "%s, %s with MSG_NOSIGNAL: r %ld errno %d, %d signals", name, how == 0 ? "send" : how == 1 ? "sendto" : "sendmsg", r, e, (int)pipes);
        pipes = 0;
        errno = 0;
        r = how == 2 ? write(s, "hi", 2) : send(s, "hi", 2, 0);
        e = errno;
        dg = kind == 1 && (e == ECONNREFUSED || e == ENOTCONN);
        CHECK(r < 0 && ((e == EPIPE && pipes == 1) || (dg && pipes == 0)),
              "%s, %s without: r %ld errno %d, %d signals", name, how == 2 ? "write" : "send", r, e, (int)pipes);
        close(s);
    }
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    signal(SIGPIPE, on_pipe);
    int c0 = socket(AF_INET, SOCK_DGRAM, 0);   /* loopback up (a bare boot has it down) */
    struct ifreq ifr = { .ifr_name = "lo" };
    if (c0 >= 0 && ioctl(c0, SIOCGIFFLAGS, &ifr) == 0 && !(ifr.ifr_flags & IFF_UP)) {
        ifr.ifr_flags |= IFF_UP;
        ioctl(c0, SIOCSIFFLAGS, &ifr);
    }
    close(c0);
    one(0, "unix stream");
    one(1, "unix datagram");
    one(2, "tcp");
    if (!bad)
        printf("sigpipetest: ok\n");
    return bad;
}

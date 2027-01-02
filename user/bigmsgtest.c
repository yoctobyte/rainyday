/* Rainyday: a blocking call on a stream socket moves all it was asked to
   (ticket 0164): write, writev, send and sendmsg of more than the buffers
   hold return when all is sent, recv and recvmsg with MSG_WAITALL when all
   is there; over a UNIX stream and TCP. Short only for a reason: not
   blocking, the end, the peer gone (and then no SIGPIPE: part was sent), a
   signal, SO_SNDTIMEO. Descriptors go with the first byte of a big message,
   once. A datagram goes whole or not at all. "bigmsgtest: ok". The same on Linux. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#define BIG (1 << 20)
static unsigned char out[BIG], in[BIG + 16];
static int bad;
static volatile int pipes, alarms;

static void on_pipe(int n) { (void)n; pipes++; }
static void on_alarm(int n) { (void)n; alarms++; }

static void check(const char *who, const char *what, int ok, long got)
{
    if (!ok) {
        printf("bigmsgtest: FAIL %s: %s (%ld, errno %d)\n", who, what, got, errno);
        bad = 1;
    } else if (getenv("SAY")) {
        printf("bigmsgtest: (%s: %s: %ld)\n", who, what, got);
    }
}

static void nap(int ms)
{
    struct timespec t = { ms / 1000, ms % 1000 * 1000000L };
    nanosleep(&t, 0);
}

static int pair(int tcp, int *p)
{
    if (!tcp)
        return socketpair(AF_UNIX, SOCK_STREAM, 0, p);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t n = sizeof a;
    int l = socket(AF_INET, SOCK_STREAM, 0);
    p[0] = socket(AF_INET, SOCK_STREAM, 0);
    if (bind(l, (void *)&a, n) || listen(l, 1) || getsockname(l, (void *)&a, &n) || connect(p[0], (void *)&a, n))
        return -1;
    p[1] = accept(l, 0, 0);
    close(l);
    return p[1] < 0 ? -1 : 0;
}

/* the other side: reads `most` bytes in odd pieces, slowly at first; or
   writes them so */
struct side {
    int fd, writes;                     /* (writes 2: and then the end) */
    size_t most, did;
    int alarm;                          /* SIGALRM 200 ms after its last byte */
};

static void *other(void *arg)
{
    struct side *s = arg;
    size_t k = 1;
    sigset_t all;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, 0);
    nap(30);
    while (s->did < s->most) {
        size_t n = s->most - s->did < k ? s->most - s->did : k;
        ssize_t r = s->writes ? write(s->fd, out + s->did, n) : read(s->fd, in + s->did, n);
        if (r <= 0)
            break;
        s->did += (size_t)r;
        k = k * 3 + 7 > 50000 ? 1000 : k * 3 + 7;
        if (k < 8000)
            nap(1);
    }
    if (s->alarm) {
        struct itimerval it = { .it_value = { 0, 200000 } };
        setitimer(ITIMER_REAL, &it, 0);
    }
    if (s->writes == 2)
        shutdown(s->fd, SHUT_WR);
    return 0;
}

static long send_by(int how, int fd, size_t n)
{
    struct iovec v[4] = { { out, 1 }, { out + 1, 99999 }, { out + 100000, 0 }, { out + 100000, n - 100000 } };
    struct msghdr m = { .msg_iov = v, .msg_iovlen = 4 };
    switch (how) {
    case 0: return write(fd, out, n);
    case 1: return writev(fd, v, 4);
    case 2: return send(fd, out, n, 0);
    default: return sendmsg(fd, &m, 0);
    }
}

static long recv_by(int how, int fd, size_t n, unsigned *fl)
{
    struct iovec v[4] = { { in, 1 }, { in + 1, 99999 }, { in + 100000, 0 }, { in + 100000, n - 100000 } };
    struct msghdr m = { .msg_iov = v, .msg_iovlen = 4 };
    if (!how)
        return recv(fd, in, n, MSG_WAITALL);
    long r = recvmsg(fd, &m, MSG_WAITALL);
    *fl = (unsigned)m.msg_flags;
    return r;
}

static void family(int tcp)
{
    static const char *names[2][4] = { { "UNIX write", "UNIX writev", "UNIX send", "UNIX sendmsg" },
                                       { "TCP write", "TCP writev", "TCP send", "TCP sendmsg" } };
    int p[2];
    pthread_t t;
    long r;
    for (int how = 0; how < 4; how++) {
        const char *who = names[tcp][how];
        if (pair(tcp, p) < 0) {
            check(who, "a pair", 0, 0);
            return;
        }
        struct side s = { p[1], 0, BIG, 0, 0 };
        memset(in, 0, sizeof in);
        pthread_create(&t, 0, other, &s);
        r = send_by(how, p[0], BIG);
        check(who, "all of a megabyte", r == BIG, r);
        shutdown(p[0], SHUT_WR);
        pthread_join(t, 0);
        check(who, "... as sent", s.did == BIG && !memcmp(in, out, BIG), (long)s.did);
        /* not blocking: what fits */
        close(p[0]), close(p[1]);
        pair(tcp, p);
        int sz = 20000;
        setsockopt(p[0], SOL_SOCKET, SO_SNDBUF, &sz, sizeof sz);
        fcntl(p[0], F_SETFL, O_NONBLOCK);
        for (r = 0; r >= 0 && r < 100 * (long)BIG; ) {
            long k = send_by(how, p[0], BIG);
            if (k < 0) {
                check(who, "not blocking, full", errno == EAGAIN && r > 0, r);
                break;
            }
            r += k;
        }
        /* a signal: what was sent (a full buffer, part of it read again) */
        fcntl(p[0], F_SETFL, 0);
        struct side a = { p[1], 0, 300000 < r ? 300000 : (size_t)r, 0, 1 };     /* (the alarm once there is room, however slow the host) */
        alarms = 0;
        pthread_create(&t, 0, other, &a);
        long k = send_by(how, p[0], BIG);
        check(who, "a signal: the part sent", alarms == 1 && k > 0 && k < BIG, k);
        pthread_join(t, 0);
        /* SO_SNDTIMEO: the same */
        while (recv(p[1], in, BIG, MSG_DONTWAIT) > 0)
            ;
        struct timeval tv = { 0, 200000 };
        setsockopt(p[0], SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        long all = 0;
        for (int i = 0; i < 100 && (k = send_by(how, p[0], BIG)) == BIG; i++)
            all += k;
        check(who, "SO_SNDTIMEO: the part sent", k > 0 && k < BIG, k);
        close(p[0]), close(p[1]);
        /* the reader goes */
        if (!tcp) {
            pair(0, p);
            struct side g = { p[1], 0, 300000, 0, 0 };
            pipes = 0;
            int pid = fork();
            if (!pid) {
                close(p[0]);
                other(&g);
                _exit(0);
            }
            close(p[1]);
            r = send_by(how, p[0], BIG);
            check(who, "the reader gone: the part sent", r >= 300000 && r < BIG, r);
            check(who, "... and no SIGPIPE", pipes == 0, pipes);
            r = send_by(how, p[0], BIG);
            check(who, "... the next: EPIPE and SIGPIPE", r == -1 && errno == EPIPE && pipes == 1, r);
            close(p[0]);
            while (wait4(pid, 0, 0, 0) < 0 && errno == EINTR)
                ;
        }
    }
    for (int how = 0; how < 2; how++) {
        const char *who = tcp ? how ? "TCP recvmsg" : "TCP recv" : how ? "UNIX recvmsg" : "UNIX recv";
        unsigned fl = 0;
        if (pair(tcp, p) < 0)
            return;
        struct side s = { p[1], 1, BIG, 0, 0 };
        memset(in, 0, sizeof in);
        pthread_create(&t, 0, other, &s);
        r = recv_by(how, p[0], BIG, &fl);
        check(who, "MSG_WAITALL: a megabyte", r == BIG && !memcmp(in, out, BIG) && !(fl & MSG_TRUNC), r);
        if (r != BIG)
            shutdown(p[0], SHUT_RD), close(p[0]), p[0] = -1;
        pthread_join(t, 0);
        if (p[0] < 0) {
            close(p[1]);
            continue;
        }
        s = (struct side){ p[1], 2, 200001, 0, 0 };
        memset(in, 0, sizeof in);
        pthread_create(&t, 0, other, &s);
        r = recv_by(how, p[0], BIG, &fl);
        pthread_join(t, 0);
        check(who, "MSG_WAITALL: the stream's end", r == 200001 && !memcmp(in, out, 200001) && !(fl & MSG_TRUNC), r);
        close(p[0]), close(p[1]);
    }
}

/* a descriptor with the first byte of 300000, once */
static void rights(void)
{
    int p[2], q[2], got = 0, fds = 0;
    char c[CMSG_SPACE(sizeof(int))];
    socketpair(AF_UNIX, SOCK_STREAM, 0, p);
    if (pipe(q))
        return;
    int pid = fork();
    if (!pid) {
        struct iovec v[2] = { { out, 7 }, { out + 7, 299993 } };
        memset(c, 0, sizeof c);
        struct msghdr m = { .msg_iov = v, .msg_iovlen = 2, .msg_control = c, .msg_controllen = sizeof c };
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET, h->cmsg_type = SCM_RIGHTS, h->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(h), &q[1], sizeof(int));
        close(p[1]);
        _exit(sendmsg(p[0], &m, 0) == 300000 ? 0 : 1);
    }
    close(p[0]);
    close(q[1]);
    memset(in, 0, sizeof in);
    for (;;) {
        struct iovec v = { in + got, 30000 };
        struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = c, .msg_controllen = sizeof c };
        ssize_t r = recvmsg(p[1], &m, 0);
        if (r <= 0)
            break;
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        if (h && h->cmsg_type == SCM_RIGHTS) {
            int fd;
            memcpy(&fd, CMSG_DATA(h), sizeof fd);
            check("descriptors", "with the first byte", got == 0, got);
            check("descriptors", "the pipe", write(fd, "x", 1) == 1 && read(q[0], c, 1) == 1 && c[0] == 'x', fd);
            close(fd);
            fds++;
        }
        got += (int)r;
    }
    int st = -1;
    while (wait4(pid, &st, 0, 0) < 0 && errno == EINTR)
        ;
    check("descriptors", "sendmsg sent all", st == 0, st);
    check("descriptors", "all the bytes", got == 300000 && !memcmp(in, out, 300000), got);
    check("descriptors", "one, once", fds == 1, fds);
    close(p[1]), close(q[0]);
}

/* a big datagram: whole, or refused (here past 65535 bytes, on Linux past
   SO_SNDBUF): never cut, never two */
static void datagrams(int type)
{
    static const size_t sizes[] = { 65535, 65536, 65537, 100000, 150000 };
    const char *who = type == SOCK_DGRAM ? "a UNIX datagram" : "a UNIX packet";
    for (unsigned i = 0; i < 5; i++)
        for (int how = 0; how < 4; how++) {
            int p[2];
            socketpair(AF_UNIX, type | SOCK_NONBLOCK, 0, p);
            long n = (long)sizes[i], r;
            if (n < 100001 && how % 2)
                r = how == 1 ? writev(p[0], (struct iovec[]){ { out, 9 }, { out + 9, sizes[i] - 9 } }, 2) : -1;
            else
                r = send_by(how, p[0], sizes[i]);
            if (how == 3 && n < 100001) {
                close(p[0]), close(p[1]);
                continue;
            }
            check(who, "sent whole or refused", r == n || (r < 0 && errno == EMSGSIZE && n > 65535), r);
            memset(in, 0, (size_t)n);
            long g = recv(p[1], in, BIG, 0);
            check(who, "... and so read", r < 0 ? g < 0 : g == n && !memcmp(in, out, (size_t)n), g);
            check(who, "... once", recv(p[1], in, BIG, 0) < 0, n);
            close(p[0]), close(p[1]);
        }
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    struct sigaction sa = { .sa_handler = on_pipe };
    sigaction(SIGPIPE, &sa, 0);
    sa.sa_handler = on_alarm;
    sigaction(SIGALRM, &sa, 0);
    struct ifreq ifr = { .ifr_name = "lo" };
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    if (ioctl(u, SIOCGIFFLAGS, &ifr) == 0 && !(ifr.ifr_flags & IFF_UP)) {
        ifr.ifr_flags |= IFF_UP;
        ioctl(u, SIOCSIFFLAGS, &ifr);
    }
    close(u);
    unsigned x = 1;
    for (int i = 0; i < BIG; i++)
        out[i] = (unsigned char)((x = x * 1103515245 + 12345) >> 16);
    family(0);
    rights();
    datagrams(SOCK_DGRAM);
    datagrams(SOCK_SEQPACKET);
    family(1);
    printf("bigmsgtest: %s\n", bad ? "FAILED" : "ok");
    return bad;
}

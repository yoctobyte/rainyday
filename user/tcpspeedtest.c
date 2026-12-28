/* Rainyday TCP speed test (ticket 0164): one connection to ourselves, a
   writer and a reader: MiB per second passed and per second of CPU time
   (what a crowded host leaves of the first says little), for a few sizes
   of write, over IPv4 and IPv6; and the round trip of one byte. It fails
   only if bytes are lost or wrong.

   Copyright (c) 2026 René Tegel. SPDX-License-Identifier: MIT */
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int bad;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static double cpu(int who)
{
    struct rusage r;
    getrusage(who, &r);
    return (double)(r.ru_utime.tv_sec + r.ru_stime.tv_sec) + (double)(r.ru_utime.tv_usec + r.ru_stime.tv_usec) / 1e6;
}

/* how long the machine's CPUs were idle so far (one CPU: more than a little of it means both ends waited) */
static double idle(void)
{
    unsigned long long x = 0;
    FILE *f = fopen("/proc/stat", "r");
    if (f && fscanf(f, "cpu %*u %*u %*u %llu", &x) != 1)
        x = 0;
    if (f)
        fclose(f);
    return (double)x / (double)sysconf(_SC_CLK_TCK);
}

/* a connection to ourselves: its two ends */
static int pair(int v6, int fd[2])
{
    struct sockaddr_in6 a6 = { .sin6_family = AF_INET6, .sin6_addr = IN6ADDR_LOOPBACK_INIT };
    struct sockaddr_in a4 = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    struct sockaddr *a = v6 ? (void *)&a6 : (void *)&a4;
    socklen_t k = v6 ? sizeof a6 : sizeof a4;
    int l = socket(a->sa_family, SOCK_STREAM, 0), one = 1;
    fd[0] = socket(a->sa_family, SOCK_STREAM, 0);
    if (l < 0 || bind(l, a, k) || listen(l, 1) || getsockname(l, a, &k) || connect(fd[0], a, k) ||
        (fd[1] = accept(l, 0, 0)) < 0) {
        printf("tcpspeedtest: FAIL IPv%d connection (errno %d)\n", v6 ? 6 : 4, errno);
        bad = 1;
        return -1;
    }
    close(l);
    setsockopt(fd[0], IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    setsockopt(fd[1], IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return 0;
}

static unsigned char buf[1 << 18];

static void stream(int v6, size_t size, double secs)
{
    int fd[2];
    if (pair(v6, fd))
        return;
    double child = cpu(RUSAGE_CHILDREN), self = cpu(RUSAGE_SELF), idle0 = idle(), t0 = now();
    pid_t p = fork();
    if (p == 0) {                       /* each write begins with the place it has in the stream */
        close(fd[1]);
        unsigned long long at = 0;
        while (now() - t0 < secs)
            for (int i = 0; i < 16; i++) {
                for (size_t o = at % 4096 ? 4096 - at % 4096 : 0; o + 8 <= size; o += 4096) {
                    unsigned long long v = at + o;
                    memcpy(buf + o, &v, 8);
                }
                if (write(fd[0], buf, size) != (ssize_t)size)
                    _exit(1);
                at += size;
            }
        _exit(0);
    }
    close(fd[0]);
    unsigned long long got = 0, wrong = 0;
    ssize_t n;
    while ((n = read(fd[1], buf, sizeof buf)) > 0) {
        for (size_t o = got % 4096 ? 4096 - got % 4096 : 0; o + 8 <= (size_t)n; o += 4096) {
            unsigned long long v;
            memcpy(&v, buf + o, 8);
            wrong += v != got + o && size % 4096 == 0;
        }
        got += (unsigned long long)n;
    }
    double t = now() - t0, waited = (idle() - idle0) / t / (double)sysconf(_SC_NPROCESSORS_ONLN);
    int st = -1, mss = 0;
    socklen_t k = sizeof mss;
    getsockopt(fd[1], IPPROTO_TCP, TCP_MAXSEG, &mss, &k);
    waitpid(p, &st, 0);
    close(fd[1]);
    double c = cpu(RUSAGE_CHILDREN) - child + cpu(RUSAGE_SELF) - self, mib = (double)got / 1048576;
    printf("tcpspeedtest: (IPv%d, writes of %zu: %.0f MiB/s, %.0f a CPU second, %.0f %% idle; segments of %d)\n", v6 ? 6 : 4, size,
           mib / t, c > 0 ? mib / c : 0, waited * 100, mss);
    if (n < 0 || st || wrong || !got) {
        printf("tcpspeedtest: FAIL read %zd, writer %#x, %llu places wrong of %llu bytes (errno %d)\n", n, st, wrong, got, errno);
        bad = 1;
    }
}

static void trips(int v6)
{
    int fd[2];
    if (pair(v6, fd))
        return;
    enum { N = 2000 };
    char c = 0;
    double child = cpu(RUSAGE_CHILDREN), self = cpu(RUSAGE_SELF), t0 = now();
    pid_t p = fork();
    if (p == 0) {
        close(fd[0]);
        while (read(fd[1], &c, 1) == 1)
            if (write(fd[1], &c, 1) != 1)
                break;
        _exit(0);
    }
    close(fd[1]);
    int i;
    for (i = 0; i < N; i++)
        if (write(fd[0], &c, 1) != 1 || read(fd[0], &c, 1) != 1)
            break;
    double t = now() - t0;
    close(fd[0]);
    waitpid(p, 0, 0);
    double u = cpu(RUSAGE_CHILDREN) - child + cpu(RUSAGE_SELF) - self;
    printf("tcpspeedtest: (IPv%d, one byte there and back: %.1f us, %.1f of CPU time)\n", v6 ? 6 : 4, t / N * 1e6, u / N * 1e6);
    if (i < N) {
        printf("tcpspeedtest: FAIL round trip %d (errno %d)\n", i, errno);
        bad = 1;
    }
}

int main(void)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    struct ifreq r = { .ifr_name = "lo" };      /* (a bare guest's is down) */
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (!ioctl(s, SIOCGIFFLAGS, &r) && !(r.ifr_flags & IFF_UP)) {
        r.ifr_flags |= IFF_UP;
        ioctl(s, SIOCSIFFLAGS, &r);
    }
    close(s);
    double secs = getenv("SECONDS") ? atof(getenv("SECONDS")) : 0.4;
    stream(0, 100, secs);
    stream(0, 4096, secs);
    stream(0, 65536, secs);
    stream(0, 1 << 18, secs);
    stream(1, 65536, secs);
    trips(0);
    trips(1);
    if (!bad)
        printf("tcpspeedtest: ok\n");
    return bad;
}

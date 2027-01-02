/* Rainyday: TCP connections over lo are made at once (0164): 200 of them,
   one after another, wait for no timer (each took 10 ms, the tick: the
   answer to a packet still being handled was left for it); and one from a
   port whose last connection is still in TIME_WAIT at the server is taken
   (its SYN was dropped, and came again a second later); and idle ones take
   little memory (1 MiB each, both ends' rings whole). The same on Linux. Prints "conntest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static void server(int l)
{
    char b[64];
    for (;;) {
        int c = accept(l, 0, 0);
        if (c >= 0 && read(c, b, sizeof b) > 0 && write(c, "yes", 3) < 0)
            _exit(1);
        close(c);                       /* (first: TIME_WAIT is this side's) */
    }
}

static int bad;

/* one connection, from port (0: any): the time connect took, ms */
static double one(struct sockaddr_in to, int port)
{
    int c = socket(AF_INET, SOCK_STREAM, 0), on = 1;
    struct sockaddr_in me = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK), .sin_port = htons((uint16_t)port) };
    char b[8];
    setsockopt(c, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    if (port && bind(c, (void *)&me, sizeof me)) {
        printf("conntest: FAIL bind (errno %d)\n", errno);
        bad = 1;
    }
    double t = now();
    int r = connect(c, (void *)&to, sizeof to);
    t = now() - t;
    if (r || write(c, "hi", 2) != 2 || read(c, b, sizeof b) != 3 || read(c, b, sizeof b) != 0) {
        printf("conntest: FAIL a connection (errno %d)\n", errno);
        bad = 1;
    }
    close(c);
    return t;
}

static long free_kb(void)
{
    char l[100];
    long kb = -1;
    FILE *f = fopen("/proc/meminfo", "r");
    while (f && fgets(l, sizeof l, f))
        if (sscanf(l, "MemFree: %ld", &kb) == 1)
            break;
    if (f)
        fclose(f);
    return kb;
}

/* N connections open at once, nothing sent */
#define N 100
static double idle(void)     /* ms a connect */
{
    static int c[N], d[N];
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t n = sizeof a;
    int l = socket(AF_INET, SOCK_STREAM, 0), ok = bind(l, (void *)&a, n) == 0 && listen(l, 16) == 0 &&
                                                 getsockname(l, (void *)&a, &n) == 0;
    long was = free_kb();
    double t = 0;
    for (int i = 0; i < N; i++) {
        c[i] = socket(AF_INET, SOCK_STREAM, 0);
        double t0 = now();
        ok &= connect(c[i], (void *)&a, sizeof a) == 0;
        t += now() - t0;
        ok &= (d[i] = accept(l, 0, 0)) >= 0;
    }
    long kb = (was - free_kb()) / N;
    printf("conntest: (idle: %.0f us a connect, %ld KiB a connection)\n", t * 1e3 / N, kb);
    t /= N;
    if (!ok || kb > 300) {
        printf("conntest: FAIL idle connections (ok %d, %ld KiB each)\n", ok, kb);
        bad = 1;
    }
    for (int i = 0; i < N; i++)
        close(c[i]), close(d[i]);
    close(l);
    return t;
}

int main(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq q;
    memset(&q, 0, sizeof q);
    strcpy(q.ifr_name, "lo");
    if (ioctl(s, SIOCGIFFLAGS, &q) == 0 && !(q.ifr_flags & IFF_UP)) {
        q.ifr_flags |= IFF_UP;
        ioctl(s, SIOCSIFFLAGS, &q);
    }
    close(s);
    int l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t n = sizeof a;
    if (bind(l, (void *)&a, sizeof a) || listen(l, 16) || getsockname(l, (void *)&a, &n)) {
        printf("conntest: FAIL listen (errno %d)\n", errno);
        return 1;
    }
    double most = 5 + 2 * idle();       /* (a slow CPU's own time; a wait for the tick is about 10 ms) */
    fflush(stdout);
    pid_t p = fork();
    if (p == 0)
        server(l);
    int quick = 0;
    double best = 1e9, sum = 0;
    for (int i = 0; i < 200; i++) {
        double t = one(a, 0);
        quick += t < most;
        sum += t;
        best = t < best ? t : best;
    }
    printf("conntest: (%.2f ms a round, %.2f the quickest)\n", sum / 200, best);
    if (quick < 100) {                  /* (none, when each waited for a 10 ms tick; an emulated CPU misses some) */
        printf("conntest: FAIL %d of 200 made within %.1f ms\n", quick, most);
        bad = 1;
    }
    for (int i = 0; i < 5; i++) {
        double t = one(a, 47123);
        if (t > 500) {
            printf("conntest: FAIL again from the same port: %.0f ms\n", t);
            bad = 1;
        }
    }
    kill(p, SIGKILL);
    waitpid(p, 0, 0);
    if (!bad)
        printf("conntest: ok\n");
    return bad;
}

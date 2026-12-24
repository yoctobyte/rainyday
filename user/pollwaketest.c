/* pollwaketest: keyed wakeups of pollers (ticket 0082). An eventfd's
   changes wake only those that looked at it: poll, select, epoll_wait,
   poll on an epoll, a blocking read, a writer waiting for room each still
   wake when they should; a poller on something else is left asleep (its
   resumes counted by /proc/kprof's lock-hold lines) */
#define _GNU_SOURCE
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("pollwaketest: FAIL "); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static void later_write(int fd, uint64_t v)
{
    if (fork() == 0) {
        usleep(50000);
        (void)!write(fd, &v, 8);
        _exit(0);
    }
}

static void later_read(int fd)
{
    if (fork() == 0) {
        usleep(50000);
        uint64_t v;
        (void)!read(fd, &v, 8);
        _exit(0);
    }
}

static void reap(void) { while (wait(0) > 0) {} }

/* a FIFO's reader opened O_NONBLOCK before any writer: no hang-up until one
   has come and gone (Linux's fifo(7); crun) */
static int fifo_waits(void)
{
    const char *p = "/tmp/pollwake.fifo";
    unlink(p);
    if (mkfifo(p, 0600))
        return 0;
    int r = open(p, O_RDONLY | O_NONBLOCK);
    struct pollfd f = { r, POLLIN, 0 };
    int none = poll(&f, 1, 50);
    int w = open(p, O_WRONLY);
    int opened = poll(&f, 1, 50);
    int in = write(w, "x", 1) == 1 && poll(&f, 1, 1000) == 1 && f.revents == POLLIN;
    char c;
    in &= read(r, &c, 1) == 1;
    close(w);
    int hup = poll(&f, 1, 1000) == 1 && f.revents == POLLHUP;
    int again = open(p, O_RDONLY | O_NONBLOCK);
    f.fd = again;
    int late = poll(&f, 1, 50);
    close(r), close(again), unlink(p);
    return none == 0 && opened == 0 && in && hup && late == 0;
}

#ifdef SYS_poll
#define POLL_NR SYS_poll
#else
#define POLL_NR SYS_ppoll
#endif

/* the times a pipe's poller ran while an eventfd and another pipe changed
   300 times each (kprof's count; -1: not found) */
static long long poller_runs(int kp, int *ok)
{
    uint64_t v;
    int pp[2];
    (void)!pipe(pp);
    (void)!write(kp, "1", 1);
    pid_t c = fork();
    if (c == 0) {
        struct pollfd q = { pp[0], POLLIN, 0 };
        _exit(poll(&q, 1, 60000) == 1 ? 0 : 1);
    }
    usleep(100000);
    int e2 = eventfd(0, 0), p2[2];
    (void)!pipe(p2);
    struct pollfd q2 = { p2[0], POLLIN, 0 };
    for (int i = 0; i < 300; i++) {     /* (paced: each wakeup has time to be run) */
        v = 1;
        (void)!write(e2, &v, 8);
        (void)!read(e2, &v, 8);
        (void)!poll(&q2, 1, 0);         /* (another pipe, looked at: its writes wake its pollers) */
        (void)!write(p2[1], "y", 1);
        (void)!read(p2[0], &v, 1);
        usleep(200);
    }
    (void)!write(pp[1], "x", 1);
    int st;
    waitpid(c, &st, 0);
    (void)!write(kp, "0", 1);
    *ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    static char rep[65536];
    long n = 0, k;
    lseek(kp, 0, SEEK_SET);
    while ((k = read(kp, rep + n, sizeof rep - 1 - n)) > 0) n += k;
    rep[n] = 0;
    char key[64];
    unsigned long long cnt = 0, ns;
    snprintf(key, sizeof key, " %d hold%d ", c, POLL_NR);
    char *l = strstr(rep, key);
    if (l)
        sscanf(l + strlen(key), "%llu %llu", &cnt, &ns);
    close(pp[0]); close(pp[1]); close(e2); close(p2[0]); close(p2[1]);
    return l ? (long long)cnt : -1;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    uint64_t v;
    int e = eventfd(0, 0);
    /* poll */
    later_write(e, 1);
    struct pollfd p = { e, POLLIN, 0 };
    CHECK(poll(&p, 1, 5000) == 1 && (p.revents & POLLIN), "poll woken by the eventfd");
    (void)!read(e, &v, 8);
    reap();
    /* select */
    later_write(e, 1);
    fd_set r; FD_ZERO(&r); FD_SET(e, &r);
    struct timeval tv = { 5, 0 };
    CHECK(select(e + 1, &r, 0, 0, &tv) == 1, "select woken");
    (void)!read(e, &v, 8);
    reap();
    /* epoll_wait */
    int ep = epoll_create1(0);
    struct epoll_event ev = { EPOLLIN, { .fd = e } }, out;
    epoll_ctl(ep, EPOLL_CTL_ADD, e, &ev);
    later_write(e, 1);
    CHECK(epoll_wait(ep, &out, 1, 5000) == 1, "epoll_wait woken");
    reap();
    (void)!read(e, &v, 8);
    /* poll on the epoll */
    later_write(e, 1);
    struct pollfd pe = { ep, POLLIN, 0 };
    CHECK(poll(&pe, 1, 5000) == 1, "poll on an epoll woken");
    (void)!read(e, &v, 8);
    reap();
    /* a blocking read */
    later_write(e, 7);
    CHECK(read(e, &v, 8) == 8 && v == 7, "a blocking read woken");
    reap();
    /* a writer waiting for room, woken by a read; and a poller for room */
    v = UINT64_MAX - 1;
    CHECK(write(e, &v, 8) == 8, "filled");
    later_read(e);
    v = 1;
    CHECK(write(e, &v, 8) == 8, "a writer waiting for room woken");
    reap();
    (void)!read(e, &v, 8);
    v = UINT64_MAX - 1;
    (void)!write(e, &v, 8);
    later_read(e);
    struct pollfd po = { e, POLLOUT, 0 };
    CHECK(poll(&po, 1, 5000) == 1 && (po.revents & POLLOUT), "poll for room woken");
    reap();
    /* a poller on a pipe sleeps through an eventfd's changes; once more
       with new objects if it did not: the kernel's poll keys are a 64-bit
       filter, and the eventfd or the other pipe may share the poller's
       bit (one run in about 30; 0192's review) */
    int kp = open("/proc/kprof", O_RDWR);
    if (kp >= 0) {
        int ok = 0;
        long long cnt = -1;
        for (int round = 0; round < 2 && (cnt < 0 || cnt >= 30); round++)
            cnt = poller_runs(kp, &ok);
        CHECK(ok, "the pipe's poller woken by the pipe");
        CHECK(cnt >= 0 && cnt < 30, "the pipe's poller resumed %lld times by 600 eventfd changes and 600 on another pipe, twice", cnt);
        printf("pollwaketest: the pipe's poller ran %lld times\n", cnt);
    }
    CHECK(fifo_waits(), "a FIFO without a writer yet: no hang-up");
    if (fails)
        return 1;
    printf("pollwaketest: ok\n");
    return 0;
}

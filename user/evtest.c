/* Rainyday: the event files. eventfd (counter and semaphore modes, blocking
   and not), timerfd (one-shot and periodic, relative and absolute, its
   remaining time), signalfd (a blocked signal read as a record), epoll
   (level-triggered, one-shot, a pipe, a timerfd and an eventfd in one set,
   a timeout, an epoll inside an epoll) and ppoll's signal mask.
   Prints "evtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("evtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static long ms_since(const struct timespec *t0)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (t.tv_sec - t0->tv_sec) * 1000 + (t.tv_nsec - t0->tv_nsec) / 1000000;
}

static int got_usr2;
static void on_usr2(int s) { (void)s; got_usr2 = 1; }

int main(void)
{
    uint64_t v;
    struct timespec t0;

    /* eventfd */
    int e = eventfd(3, EFD_NONBLOCK);
    check("eventfd", e >= 0);
    check("eventfd read", read(e, &v, 8) == 8 && v == 3);
    check("eventfd empty", read(e, &v, 8) == -1 && errno == EAGAIN);
    v = 5;
    check("eventfd write", write(e, &v, 8) == 8 && write(e, &v, 8) == 8);
    check("eventfd sums", read(e, &v, 8) == 8 && v == 10);
    check("eventfd short read", read(e, &v, 4) == -1 && errno == EINVAL);
    close(e);
    e = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK);
    check("semaphore", read(e, &v, 8) == 8 && v == 1 && read(e, &v, 8) == 8 && v == 1 &&
                       read(e, &v, 8) == -1 && errno == EAGAIN);
    close(e);
    struct stat st;
    e = eventfd(0, 0);
    check("fstat anon", fstat(e, &st) == 0 && (st.st_mode & S_IFMT) == 0);
    char link[64] = "";
    char path[64];
    snprintf(path, sizeof path, "/proc/self/fd/%d", e);
    ssize_t k = readlink(path, link, sizeof link - 1);
    check("fd name", k > 0 && strcmp(link, "anon_inode:[eventfd]") == 0);
    check("dup2 high", dup2(e, 1000) == 1000);
    memset(link, 0, sizeof link);
    k = readlink("/proc/self/fd/1000", link, sizeof link - 1);
    check("fd 1000's name", k > 0 && strcmp(link, "anon_inode:[eventfd]") == 0);
    close(1000);
    if (fork() == 0) {          /* a blocked reader woken by a write */
        usleep(50000);
        v = 7;
        if (write(e, &v, 8) != 8)
            _exit(1);
        _exit(0);
    }
    check("eventfd blocks then reads", read(e, &v, 8) == 8 && v == 7);
    wait(0);

    /* timerfd */
    int t = timerfd_create(CLOCK_MONOTONIC, 0);
    check("timerfd", t >= 0);
    struct itimerspec its = { { 0, 0 }, { 0, 100 * 1000000 } }, cur;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    check("settime", timerfd_settime(t, 0, &its, 0) == 0);
    check("gettime", timerfd_gettime(t, &cur) == 0 && cur.it_value.tv_nsec > 0);
    check("one shot", read(t, &v, 8) == 8 && v == 1);
    long ms = ms_since(&t0);
    check("after 100 ms", ms >= 90 && ms < 400);
    check("disarmed", timerfd_gettime(t, &cur) == 0 && cur.it_value.tv_sec == 0 &&
                      cur.it_value.tv_nsec == 0);
    its.it_interval.tv_nsec = 20 * 1000000;
    its.it_value.tv_nsec = 20 * 1000000;
    timerfd_settime(t, 0, &its, 0);
    usleep(110000);
    check("periodic counts", read(t, &v, 8) == 8 && v >= 4 && v <= 7);
    its.it_interval.tv_nsec = 0;
    its.it_value.tv_nsec = 0;
    timerfd_settime(t, 0, &its, 0);
    int fl = fcntl(t, F_GETFL);
    fcntl(t, F_SETFL, fl | O_NONBLOCK);
    check("stopped", read(t, &v, 8) == -1 && errno == EAGAIN);
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    int ta = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK);
    struct itimerspec abs = { { 0, 0 }, { now.tv_sec - 5, 0 } };
    check("absolute, past", timerfd_settime(ta, TFD_TIMER_ABSTIME, &abs, 0) == 0 &&
                            read(ta, &v, 8) == 8 && v == 1);
    close(ta);

    /* signalfd */
    sigset_t m;
    sigemptyset(&m);
    sigaddset(&m, SIGUSR1);
    sigprocmask(SIG_BLOCK, &m, 0);
    int s = signalfd(-1, &m, SFD_NONBLOCK);
    check("signalfd", s >= 0);
    struct signalfd_siginfo si;
    check("nothing yet", read(s, &si, sizeof si) == -1 && errno == EAGAIN);
    kill(getpid(), SIGUSR1);
    check("signal read", read(s, &si, sizeof si) == sizeof si && si.ssi_signo == SIGUSR1);
    check("taken", read(s, &si, sizeof si) == -1 && errno == EAGAIN);

    /* epoll */
    int ep = epoll_create1(EPOLL_CLOEXEC);
    check("epoll_create1", ep >= 0);
    int p[2];
    check("pipe", pipe(p) == 0);
    e = eventfd(0, EFD_NONBLOCK);
    struct epoll_event ev = { .events = EPOLLIN, .data.u64 = 1 }, out[8];
    check("ctl add pipe", epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &ev) == 0);
    ev.data.u64 = 2;
    check("ctl add eventfd", epoll_ctl(ep, EPOLL_CTL_ADD, e, &ev) == 0);
    ev.data.u64 = 3;
    check("ctl add timerfd", epoll_ctl(ep, EPOLL_CTL_ADD, t, &ev) == 0);
    ev.data.u64 = 4;
    check("ctl add signalfd", epoll_ctl(ep, EPOLL_CTL_ADD, s, &ev) == 0);
    check("ctl add twice", epoll_ctl(ep, EPOLL_CTL_ADD, e, &ev) == -1 && errno == EEXIST);
    int f = open("/proc/self/exe", O_RDONLY);
    check("regular file refused", epoll_ctl(ep, EPOLL_CTL_ADD, f, &ev) == -1 && errno == EPERM);
    close(f);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    check("timeout", epoll_wait(ep, out, 8, 50) == 0);
    ms = ms_since(&t0);
    check("waited 50 ms", ms >= 40 && ms < 300);
    check("write x", write(p[1], "x", 1) == 1);
    int n = epoll_wait(ep, out, 8, 0);
    check("pipe ready", n == 1 && out[0].data.u64 == 1 && out[0].events == EPOLLIN);
    check("level-triggered", epoll_wait(ep, out, 8, 0) == 1);
    {   /* two at once, all 64 bits of their data (the array's stride and the padding: per arch) */
        int e2 = eventfd(1, 0), e3 = eventfd(1, 0), ep2 = epoll_create1(0);
        struct epoll_event a = { .events = EPOLLIN, .data.u64 = 0x1122334455667788ULL };
        struct epoll_event b = { .events = EPOLLIN, .data.u64 = 0x99AABBCCDDEEFF01ULL };
        epoll_ctl(ep2, EPOLL_CTL_ADD, e2, &a);
        epoll_ctl(ep2, EPOLL_CTL_ADD, e3, &b);
        int two = epoll_wait(ep2, out, 8, 0);
        check("two events, 64-bit data", two == 2 && out[0].events == EPOLLIN && out[1].events == EPOLLIN &&
              (out[0].data.u64 ^ out[1].data.u64) == (a.data.u64 ^ b.data.u64) &&
              (out[0].data.u64 == a.data.u64 || out[0].data.u64 == b.data.u64));
        close(ep2), close(e2), close(e3);
    }
    char c;
    check("read x", read(p[0], &c, 1) == 1);
    its.it_value.tv_nsec = 30 * 1000000;
    timerfd_settime(t, 0, &its, 0);
    n = epoll_wait(ep, out, 8, 1000);
    check("timerfd wakes epoll", n == 1 && out[0].data.u64 == 3);
    check("read timer", read(t, &v, 8) == 8);
    if (fork() == 0) {
        usleep(30000);
        v = 1;
        _exit(write(e, &v, 8) != 8);
    }
    n = epoll_wait(ep, out, 8, 2000);
    check("eventfd from another process", n == 1 && out[0].data.u64 == 2);
    wait(0);
    check("read eventfd", read(e, &v, 8) == 8);
    kill(getpid(), SIGUSR1);
    n = epoll_wait(ep, out, 8, 0);
    check("signalfd in epoll", n == 1 && out[0].data.u64 == 4);
    check("read signal", read(s, &si, sizeof si) == sizeof si);
    ev.events = EPOLLIN | EPOLLONESHOT;
    ev.data.u64 = 1;
    check("ctl mod", epoll_ctl(ep, EPOLL_CTL_MOD, p[0], &ev) == 0);
    check("write y", write(p[1], "y", 1) == 1);
    check("one-shot fires", epoll_wait(ep, out, 8, 0) == 1);
    check("then is quiet", epoll_wait(ep, out, 8, 0) == 0);
    check("rearmed by mod", epoll_ctl(ep, EPOLL_CTL_MOD, p[0], &ev) == 0 &&
                            epoll_wait(ep, out, 8, 0) == 1);
    check("read y", read(p[0], &c, 1) == 1);
    close(p[1]);
    ev.events = EPOLLIN;
    epoll_ctl(ep, EPOLL_CTL_MOD, p[0], &ev);
    n = epoll_wait(ep, out, 8, 0);
    check("hangup", n == 1 && (out[0].events & EPOLLHUP));
    check("ctl del", epoll_ctl(ep, EPOLL_CTL_DEL, p[0], 0) == 0 && epoll_wait(ep, out, 8, 0) == 0);
    check("del again", epoll_ctl(ep, EPOLL_CTL_DEL, p[0], 0) == -1 && errno == ENOENT);

    /* an epoll inside an epoll, and inside poll */
    int outer = epoll_create1(0);
    ev.events = EPOLLIN;
    ev.data.u64 = 9;
    check("nest", epoll_ctl(outer, EPOLL_CTL_ADD, ep, &ev) == 0);
    check("no loop", epoll_ctl(ep, EPOLL_CTL_ADD, outer, &ev) == -1 && errno == ELOOP);
    check("inner quiet", epoll_wait(outer, out, 8, 0) == 0);
    v = 1;
    check("write eventfd", write(e, &v, 8) == 8);
    n = epoll_wait(outer, out, 8, 0);
    check("inner ready", n == 1 && out[0].data.u64 == 9);
    struct pollfd pf = { .fd = ep, .events = POLLIN };
    check("poll on epoll", poll(&pf, 1, 0) == 1 && (pf.revents & POLLIN));

    /* ppoll's mask: SIGUSR2 is blocked, then let in only while waiting */
    signal(SIGUSR2, on_usr2);
    sigemptyset(&m);
    sigaddset(&m, SIGUSR2);
    sigprocmask(SIG_BLOCK, &m, 0);
    kill(getpid(), SIGUSR2);
    check("blocked", !got_usr2);
    sigset_t none;
    sigemptyset(&none);
    int pp[2];
    check("pipe 2", pipe(pp) == 0);
    struct pollfd q = { .fd = pp[0], .events = POLLIN };
    struct timespec ts = { 1, 0 };
    int r = ppoll(&q, 1, &ts, &none);
    check("ppoll interrupted", r == -1 && errno == EINTR && got_usr2);
    sigset_t after;
    sigprocmask(SIG_BLOCK, 0, &after);
    check("mask restored", sigismember(&after, SIGUSR2));

    if (!bad)
        printf("evtest: ok\n");
    return bad;
}

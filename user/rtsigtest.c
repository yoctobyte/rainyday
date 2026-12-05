/* Rainyday: real-time signals queue. Each sigqueue of a signal 32 and up
   is taken once, in order, with its own value: by sigtimedwait, by a
   signalfd, by a handler; lowest signal first; a plain signal pending
   twice is one. Setting it to SIG_IGN drops the queued ones. sd-event's
   test_rtqueue. Runs on Linux the same. Prints "rtsigtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <sys/signalfd.h>
#include <time.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("rtsigtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int got[8], ngot;
static void handler(int sig, siginfo_t *si, void *uc)
{
    (void)sig, (void)uc;
    if (ngot < 8)
        got[ngot++] = si->si_value.sival_int;
}

static void q(int sig, int v)
{
    check("sigqueue", sigqueue(getpid(), sig, (union sigval){ .sival_int = v }) == 0);
}

static int wait_one(sigset_t *set, int *sig)
{
    siginfo_t si;
    struct timespec z = { 0, 0 };
    int s = sigtimedwait(set, &si, &z);
    *sig = s;
    return s > 0 ? si.si_value.sival_int : -1;
}

int main(void)
{
    int a = SIGRTMIN + 2, b = SIGRTMIN + 3, sig;
    sigset_t m;
    sigemptyset(&m);
    sigaddset(&m, a);
    sigaddset(&m, b);
    sigaddset(&m, SIGUSR2);
    sigprocmask(SIG_BLOCK, &m, 0);

    /* sigtimedwait: lowest first, each in order; SIGUSR2 once */
    q(a, 1), q(b, 2), q(SIGUSR2, 3), q(b, 4), q(SIGUSR2, 5), q(a, 6);
    check("1st: SIGUSR2, once (the lowest)", wait_one(&m, &sig) == 3 && sig == SIGUSR2);
    check("2nd: a, 1", wait_one(&m, &sig) == 1 && sig == a);
    check("3rd: a, 6", wait_one(&m, &sig) == 6 && sig == a);
    check("4th: b, 2", wait_one(&m, &sig) == 2 && sig == b);
    check("5th: b, 4", wait_one(&m, &sig) == 4 && sig == b);
    check("none left", wait_one(&m, &sig) == -1 && errno == EAGAIN);

    /* a signalfd */
    sigset_t only;
    sigemptyset(&only);
    sigaddset(&only, b);
    int fd = signalfd(-1, &only, SFD_NONBLOCK);
    q(b, 7), q(SIGUSR2, 8), q(b, 9);
    struct signalfd_siginfo si;
    check("signalfd: 7", read(fd, &si, sizeof si) == sizeof si && si.ssi_int == 7);
    check("signalfd: 9", read(fd, &si, sizeof si) == sizeof si && si.ssi_int == 9);
    check("signalfd: empty", read(fd, &si, sizeof si) == -1 && errno == EAGAIN);
    check("SIGUSR2 left", wait_one(&m, &sig) == 8 && sig == SIGUSR2);
    close(fd);

    /* a handler: each, in order */
    struct sigaction sa = { .sa_sigaction = handler, .sa_flags = SA_SIGINFO };
    sigaction(b, &sa, 0);
    q(b, 10), q(b, 11), q(b, 12);
    sigprocmask(SIG_UNBLOCK, &m, 0);
    check("a handler: 10, 11, 12", ngot == 3 && got[0] == 10 && got[1] == 11 && got[2] == 12);
    sigprocmask(SIG_BLOCK, &m, 0);

    /* ignored: the queued ones go */
    q(a, 13), q(a, 14);
    signal(a, SIG_IGN);
    signal(a, SIG_DFL);
    sigset_t pend;
    check("ignored: gone", sigpending(&pend) == 0 && !sigismember(&pend, a));
    check("none left at the end", wait_one(&m, &sig) == -1);

    if (!bad)
        printf("rtsigtest: ok\n");
    return bad;
}

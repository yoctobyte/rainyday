/* Gibux: timers and synchronous signal waits.
   alarm, setitimer (one-shot and periodic), getitimer, sigtimedwait with a
   timeout and on a blocked, default-ignored signal (SIGCHLD, as busybox
   init uses it); CPU time accounting (times, getrusage, wait4's rusage).
   Prints "sigtest: ok" when all hold. */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile int alarms;

static void on_alarm(int sig)
{
    (void)sig;
    alarms++;
}

static int fail(const char *what)
{
    printf("sigtest: FAIL %s (errno %d)\n", what, errno);
    return 1;
}

int main(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_alarm;
    sigaction(SIGALRM, &sa, 0);

    /* alarm: a pause ends with SIGALRM; a second alarm reports what was left */
    alarm(1);
    pause();
    if (alarms != 1)
        return fail("alarm");
    alarm(5);
    unsigned left = alarm(0);
    if (left < 4 || left > 5)
        return fail("alarm left");

    /* setitimer: periodic, 50 ms */
    struct itimerval it = { { 0, 50000 }, { 0, 50000 } }, cur;
    if (setitimer(ITIMER_REAL, &it, 0) < 0)
        return fail("setitimer");
    while (alarms < 4)
        pause();
    if (getitimer(ITIMER_REAL, &cur) < 0 || cur.it_interval.tv_usec != 50000)
        return fail("getitimer");
    memset(&it, 0, sizeof it);
    setitimer(ITIMER_REAL, &it, 0);

    /* sigtimedwait: a timeout, then a child's SIGCHLD while blocked */
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGCHLD);
    sigprocmask(SIG_BLOCK, &set, 0);
    struct timespec ts = { 0, 100000000 };
    if (sigtimedwait(&set, 0, &ts) != -1 || errno != EAGAIN)
        return fail("sigtimedwait timeout");
    pid_t pid = fork();
    if (pid == 0)
        _exit(7);
    siginfo_t si;
    ts.tv_sec = 5;
    if (sigtimedwait(&set, &si, &ts) != SIGCHLD || si.si_signo != SIGCHLD)
        return fail("sigtimedwait SIGCHLD");
    int st;
    if (waitpid(pid, &st, 0) != pid || WEXITSTATUS(st) != 7)
        return fail("waitpid");
    /* a child that computes for about 0.3 s: its parent is told */
    sigprocmask(SIG_UNBLOCK, &set, 0);
    pid = fork();
    if (pid == 0) {
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        volatile unsigned long x = 0;
        do {
            for (int i = 0; i < 100000; i++)
                x += (unsigned long)i;
            clock_gettime(CLOCK_MONOTONIC, &t1);
        } while ((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000 < 300);
        _exit(0);
    }
    struct rusage ru;
    if (wait4(pid, &st, 0, &ru) != pid)
        return fail("wait4");
    long cpu_ms = ru.ru_utime.tv_sec * 1000 + ru.ru_utime.tv_usec / 1000 +
                  ru.ru_stime.tv_sec * 1000 + ru.ru_stime.tv_usec / 1000;
    struct tms tm;
    times(&tm);
    struct rusage children;
    getrusage(RUSAGE_CHILDREN, &children);
    if (cpu_ms < 200 || tm.tms_cutime + tm.tms_cstime < 20 ||
        children.ru_utime.tv_sec * 1000 + children.ru_utime.tv_usec / 1000 < 100) {
        printf("sigtest: child cpu %ld ms, cutime %ld, children utime %ld.%06ld\n", cpu_ms,
               (long)tm.tms_cutime, (long)children.ru_utime.tv_sec, (long)children.ru_utime.tv_usec);
        return fail("cpu time accounting");
    }
    printf("sigtest: ok\n");
    return 0;
}

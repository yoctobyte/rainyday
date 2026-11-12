/* Gibux: timers and synchronous signal waits.
   alarm, setitimer (one-shot and periodic), getitimer, sigtimedwait with a
   timeout and on a blocked, default-ignored signal (SIGCHLD, as busybox
   init uses it). Prints "sigtest: ok" when all hold. */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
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
    printf("sigtest: ok\n");
    return 0;
}

/* Rainyday: timers and synchronous signal waits.
   alarm, setitimer (one-shot and periodic), getitimer, sigtimedwait with a
   timeout and on a blocked, default-ignored signal (SIGCHLD, as busybox
   init uses it); CPU time accounting (times, getrusage, wait4's rusage);
   waitid (exited, killed, stopped and continued children, WNOWAIT, WNOHANG);
   the clocks: finer than the tick, sleeps never short, the CPU-time clocks.
   Prints "sigtest: ok" when all hold. */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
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

/* computes for ms of CPU time, by the process's clock (a virtual machine's
   host may take as much again of the time that passes); 20 s at most */
static void spin_cpu(long ms)
{
    struct timespec t0, t1, c0, c1;
    volatile unsigned long x = 0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c0);
    do {
        for (int i = 0; i < 100000; i++)
            x += (unsigned long)i;
        clock_gettime(CLOCK_MONOTONIC, &t1);
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c1);
    } while ((c1.tv_sec - c0.tv_sec) * 1000 + (c1.tv_nsec - c0.tv_nsec) / 1000000 < ms && t1.tv_sec - t0.tv_sec < 20);
}

/* the alternate stack read only, so that no frame can be written there: a
   SIGHUP with its handler there becomes a SIGSEGV for the program's handler
   on the normal stack (Linux's force_sigsegv), and the program goes on; one
   whose SIGSEGV handler is there too (both) is killed. The wait status. */
static volatile int segvs, hups;
static void count_sig(int s)
{
    if (s == SIGSEGV)
        segvs++;
    else
        hups++;
}

static int no_frame(int both)
{
    pid_t c = fork();
    if (c == 0) {
        size_t n = 65536;
        stack_t ss = { .ss_size = n };
        ss.ss_sp = mmap(0, n, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = count_sig;
        sa.sa_flags = both ? SA_ONSTACK : 0;
        if (ss.ss_sp == MAP_FAILED || sigaltstack(&ss, 0) || sigaction(SIGSEGV, &sa, 0))
            _exit(100);
        sa.sa_flags = SA_ONSTACK;
        sigaction(SIGHUP, &sa, 0);
        volatile double d = 123.456;
        double in = d;
        int r = kill(getpid(), SIGHUP);
        _exit(r == 0 && segvs == 1 && hups == 0 && in == d ? 0 : 10 + segvs * 2 + hups);
    }
    int st = -1;
    waitpid(c, &st, 0);
    return st;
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
        spin_cpu(300);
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
    /* the clocks */
    struct timespec res, c0, c1;
    if (clock_getres(CLOCK_MONOTONIC, &res) != 0 || res.tv_sec != 0 || res.tv_nsec > 1000)
        return fail("clock_getres: finer than a microsecond");
    int fine = 0;
    for (int i = 0; i < 20 && !fine; i++) {
        clock_gettime(CLOCK_MONOTONIC, &c0);
        fine = c0.tv_nsec % 1000000 != 0;
    }
    if (!fine)
        return fail("CLOCK_MONOTONIC finer than a millisecond");
    for (int ms = 1, late = 0; ms <= 25; ) {
        struct timespec d = { 0, ms * 1000000L };
        clock_gettime(CLOCK_MONOTONIC, &c0);
        int r = nanosleep(&d, 0);
        clock_gettime(CLOCK_MONOTONIC, &c1);
        long took = (c1.tv_sec - c0.tv_sec) * 1000000000L + (c1.tv_nsec - c0.tv_nsec);
        if (r != 0 || took < ms * 1000000L) {
            printf("sigtest: FAIL nanosleep %d ms: %d after %ld ns\n", ms, r, took);
            return fail("nanosleep never short");
        }
        if (took <= ms * 1000000L + 100000000L) {
            ms += 6;
            late = 0;
        } else if (++late == 5) {       /* (once or twice: a busy host) */
            printf("sigtest: FAIL nanosleep %d ms: %ld ns, the fifth in a row so late\n", ms, took);
            return fail("nanosleep not 100 ms late");
        }
    }
    struct timeval tv0, tv1;
    gettimeofday(&tv0, 0);
    clock_gettime(CLOCK_REALTIME, &c0);
    gettimeofday(&tv1, 0);
    if (c0.tv_sec < tv0.tv_sec || c0.tv_sec > tv1.tv_sec)
        return fail("gettimeofday agrees with CLOCK_REALTIME");
    long slept_cpu = 1000;
    for (int i = 0; i < 5 && slept_cpu > 50; i++) {     /* (what a busy host takes around the sleep is counted: the least of five) */
        struct timespec idle = { 0, 200000000L };
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c0);
        nanosleep(&idle, 0);
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c1);
        slept_cpu = (c1.tv_sec - c0.tv_sec) * 1000 + (c1.tv_nsec - c0.tv_nsec) / 1000000;
    }
    if (slept_cpu > 50) {
        printf("sigtest: FAIL %ld ms of CPU in a sleep of 200 ms\n", slept_cpu);
        return fail("CLOCK_PROCESS_CPUTIME_ID stands still in a sleep");
    }
    spin_cpu(300);
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c1);
    if (c1.tv_sec * 1000 + c1.tv_nsec / 1000000 < 200)
        return fail("CLOCK_THREAD_CPUTIME_ID counts a spin");

    /* waitid */
    pid_t c = fork();
    if (c == 0)
        _exit(7);
    memset(&si, 0xAA, sizeof si);
    if (waitid(P_PID, c, &si, WEXITED | WNOWAIT) != 0 || si.si_pid != c ||
        si.si_code != CLD_EXITED || si.si_status != 7 || si.si_signo != SIGCHLD)
        return fail("waitid WNOWAIT");
    if (waitid(P_ALL, 0, &si, WEXITED) != 0 || si.si_pid != c || si.si_status != 7)
        return fail("waitid after WNOWAIT");
    c = fork();
    if (c == 0) {
        for (;;)
            pause();
    }
    memset(&si, 0xAA, sizeof si);
    if (waitid(P_PID, c, &si, WEXITED | WNOHANG) != 0 || si.si_pid != 0)
        return fail("waitid WNOHANG");
    kill(c, SIGSTOP);
    if (waitid(P_PID, c, &si, WSTOPPED) != 0 || si.si_code != CLD_STOPPED || si.si_status != SIGSTOP)
        return fail("waitid stopped");
    kill(c, SIGCONT);
    if (waitid(P_PID, c, &si, WCONTINUED) != 0 || si.si_code != CLD_CONTINUED)
        return fail("waitid continued");
    kill(c, SIGTERM);
    if (waitid(P_PGID, 0, &si, WEXITED) != 0 || si.si_code != CLD_KILLED || si.si_status != SIGTERM)
        return fail("waitid killed");
    if (waitid(P_ALL, 0, &si, WEXITED) != -1 || errno != ECHILD)
        return fail("waitid ECHILD");
    if (waitid(P_ALL, 0, &si, 0) != -1 || errno != EINVAL)
        return fail("waitid no options");
    /* a child exited but not yet reaped: kill succeeds (as on Linux), the
       status stays its own */
    c = fork();
    if (c == 0)
        _exit(7);
    if (waitid(P_PID, c, &si, WEXITED | WNOWAIT) != 0)
        return fail("waitid nowait");
    if (kill(c, SIGKILL) != 0 || kill(c, 0) != 0)
        return fail("kill a zombie");
    if (waitpid(c, &st, 0) != c || !WIFEXITED(st) || WEXITSTATUS(st) != 7)
        return fail("zombie's status");
    if (kill(c, SIGKILL) != -1 || errno != ESRCH)
        return fail("kill the reaped");
    if ((st = no_frame(0)) != 0) {
        printf("sigtest: status %#x\n", st);
        return fail("a frame that cannot be written: SIGSEGV to its handler");
    }
    st = no_frame(1);
    if (!WIFSIGNALED(st) || WTERMSIG(st) != SIGSEGV)
        return fail("nor SIGSEGV's: killed");
    printf("sigtest: ok\n");
    return 0;
}

/* Rainyday: CPU time, user and system apart. A loop in user mode is user
   time; reading /dev/zero in big pieces is system time; sleeping is
   neither. getrusage, times, the CPU-time clocks (process and thread),
   /proc/self/stat and /proc/stat agree, and a child's times reach its
   parent through wait. ITIMER_VIRTUAL and ITIMER_PROF count the process's
   CPU time; RLIMIT_CPU sends SIGXCPU at the soft limit, SIGKILL at the
   hard one. Prints "cputimetest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <sys/time.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("cputimetest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static double now(clockid_t c)
{
    struct timespec t;
    clock_gettime(c, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static double tv(struct timeval t)
{
    return t.tv_sec + t.tv_usec / 1e6;
}

static void usage(double *u, double *s)
{
    struct rusage r;
    getrusage(RUSAGE_SELF, &r);
    *u = tv(r.ru_utime);
    *s = tv(r.ru_stime);
}

static volatile unsigned long sink;

/* (of its own CPU time: a virtual machine's host may take as much again) */
static void spin_user(double secs)
{
    double end = now(CLOCK_PROCESS_CPUTIME_ID) + secs;
    while (now(CLOCK_PROCESS_CPUTIME_ID) < end)          /* (the vDSO-less clock is a syscall: */
        for (int i = 0; i < 2000000; i++)       /*  call it rarely) */
            sink += (unsigned long)i * 7;
}

static void spin_kernel(double secs)
{
    static char buf[1 << 20];
    int fd = open("/dev/zero", O_RDONLY);
    double end = now(CLOCK_PROCESS_CPUTIME_ID) + secs;
    while (now(CLOCK_PROCESS_CPUTIME_ID) < end)
        for (int i = 0; i < 20; i++)
            if (read(fd, buf, sizeof buf) <= 0)
                break;
    close(fd);
}

/* /proc/self/stat's utime and stime (fields 14 and 15), in ticks */
static void stat_times(long *u, long *s)
{
    char b[1024];
    int fd = open("/proc/self/stat", O_RDONLY);
    int n = (int)read(fd, b, sizeof b - 1);
    close(fd);
    b[n > 0 ? n : 0] = 0;
    char *p = strrchr(b, ')');
    *u = *s = -1;
    if (p)
        sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %ld %ld", u, s);
}

static long proc_stat_sys(void)
{
    char b[256];
    int fd = open("/proc/stat", O_RDONLY);
    int n = (int)read(fd, b, sizeof b - 1);
    close(fd);
    b[n > 0 ? n : 0] = 0;
    long user, nice, sys;
    return sscanf(b, "cpu %ld %ld %ld", &user, &nice, &sys) == 3 ? sys : -1;
}

static volatile int vt, prof;
static int xfd;

static void on_vt(int sig)
{
    (void)sig;
    vt++;
}

static void on_prof(int sig)
{
    (void)sig;
    prof++;
}

static void on_xcpu(int sig)
{
    (void)sig;
    if (write(xfd, "x", 1) < 0)
        _exit(9);
}

int main(void)
{
    double u0, s0, u1, s1, u2, s2, u3, s3;
    long sys0 = proc_stat_sys();
    usage(&u0, &s0);

    spin_user(0.4);
    usage(&u1, &s1);
    check("user loop is user time", u1 - u0 > 0.3 && s1 - s0 < 0.1);

    spin_kernel(0.4);
    usage(&u2, &s2);
    check("reading is system time", s2 - s1 > 0.2 && u2 - u1 < 0.2);

    struct timespec nap = { 0, 300000000 };
    nanosleep(&nap, 0);
    usage(&u3, &s3);
    check("sleep is neither", (u3 - u2) + (s3 - s2) < 0.05);

    double clk = now(CLOCK_PROCESS_CPUTIME_ID), th = now(CLOCK_THREAD_CPUTIME_ID);
    check("process clock", clk > u3 + s3 - 0.02 && clk < u3 + s3 + 0.05);
    check("thread clock", th > u3 + s3 - 0.02 && th <= clk + 0.01);

    struct tms t;
    times(&t);
    long hz = sysconf(_SC_CLK_TCK);
    check("times", labs((long)t.tms_utime - (long)(u3 * hz)) <= 2 &&
                   labs((long)t.tms_stime - (long)(s3 * hz)) <= 2);
    long su, ss;
    stat_times(&su, &ss);
    double u4, s4;                      /* (what passed since u3 and s3, as a virtual CPU may stall) */
    usage(&u4, &s4);
    check("/proc/self/stat", su >= (long)(u3 * hz) - 2 && su <= (long)(u4 * hz) + 2 &&
                             ss >= (long)(s3 * hz) - 2 && ss <= (long)(s4 * hz) + 2);
    check("/proc/stat sys", proc_stat_sys() - sys0 >= 20);

    /* a child's times, once waited for */
    pid_t pid = fork();
    if (pid == 0) {
        spin_user(0.2);
        spin_kernel(0.2);
        _exit(0);
    }
    struct rusage r;
    int st;
    check("wait4", wait4(pid, &st, 0, &r) == pid);
    check("child's rusage", tv(r.ru_utime) > 0.12 && tv(r.ru_stime) > 0.1);
    struct rusage c;
    getrusage(RUSAGE_CHILDREN, &c);
    check("children", tv(c.ru_utime) >= tv(r.ru_utime) - 0.001 &&
                      tv(c.ru_stime) >= tv(r.ru_stime) - 0.001);
    times(&t);
    check("times children", t.tms_cutime >= 10 && t.tms_cstime >= 8);

    /* the CPU-time interval timers */
    signal(SIGVTALRM, on_vt);
    signal(SIGPROF, on_prof);
    struct itimerval it = { { 0, 50000 }, { 0, 50000 } }, got;
    check("setitimer virtual", setitimer(ITIMER_VIRTUAL, &it, 0) == 0);
    check("getitimer virtual", getitimer(ITIMER_VIRTUAL, &got) == 0 && got.it_interval.tv_usec == 50000 &&
                               got.it_value.tv_sec == 0 && got.it_value.tv_usec > 0 &&
                               got.it_value.tv_usec <= 60000);      /* (Linux adds a tick) */
    spin_user(0.3);
    int vt_spun = vt;
    nanosleep(&nap, 0);
    check("virtual fires with user time", vt_spun >= 3 && vt_spun <= 8);
    check("not while asleep", vt == vt_spun);
    it = (struct itimerval){ { 0, 0 }, { 0, 0 } };
    setitimer(ITIMER_VIRTUAL, &it, 0);
    it = (struct itimerval){ { 0, 100000 }, { 0, 100000 } };
    check("setitimer prof", setitimer(ITIMER_PROF, &it, &got) == 0 && got.it_value.tv_usec == 0);
    double cpu0 = now(CLOCK_PROCESS_CPUTIME_ID), wall0 = now(CLOCK_MONOTONIC);
    spin_kernel(0.35);
    int fired = prof;
    double cpu1 = now(CLOCK_PROCESS_CPUTIME_ID), wall1 = now(CLOCK_MONOTONIC);
    int most = (int)((cpu1 - cpu0) / 0.1) + 2;     /* (a slow machine: the loop runs past its 0.35 s) */
    if (fired < 2 || fired > most)
        printf("cputimetest: %d signals in %.3f s of CPU time, %.3f s\n", fired, cpu1 - cpu0, wall1 - wall0);
    check("prof fires with system time", fired >= 2 && fired <= most);
    it = (struct itimerval){ { 0, 0 }, { 0, 0 } };
    check("disarm", setitimer(ITIMER_PROF, &it, &got) == 0 && got.it_interval.tv_usec == 100000);
    check("getitimer off", getitimer(ITIMER_PROF, &got) == 0 && got.it_value.tv_sec == 0 &&
                           got.it_value.tv_usec == 0);
    it.it_value.tv_sec = -1;
    check("negative", setitimer(ITIMER_PROF, &it, 0) == -1 && errno == EINVAL);
    check("bad which", setitimer(3, &it, 0) == -1 && errno == EINVAL);

    /* RLIMIT_CPU: SIGXCPU after a second, SIGKILL after two */
    int pfd[2];
    if (pipe(pfd) < 0)
        return 1;
    pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        xfd = pfd[1];
        signal(SIGXCPU, on_xcpu);
        struct rlimit rl = { 1, 2 };
        if (setrlimit(RLIMIT_CPU, &rl) < 0)
            _exit(8);
        spin_user(10);
        _exit(7);
    }
    close(pfd[1]);
    getrusage(RUSAGE_CHILDREN, &c);
    double t0 = tv(c.ru_utime) + tv(c.ru_stime);
    char xs[16];
    int nx = 0, k;
    while ((k = (int)read(pfd[0], xs, sizeof xs)) > 0)
        nx += k;
    close(pfd[0]);
    waitpid(pid, &st, 0);
    getrusage(RUSAGE_CHILDREN, &c);
    double took = tv(c.ru_utime) + tv(c.ru_stime) - t0;  /* (its CPU time) */
    check("rlimit cpu", nx == 1 && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL && took > 1.5 &&
                        took < 2.6);
    if (!(nx == 1 && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL && took > 1.5 && took < 2.6))
        printf("cputimetest: xcpu %d status %#x took %.2f\n", nx, st, took);

    if (!bad)
        printf("cputimetest: ok\n");
    return bad;
}

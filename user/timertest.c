/* Rainyday: POSIX timers and siginfo. timer_create with a signal, the default
   (SIGALRM), SIGEV_NONE, SIGEV_THREAD (the C library's, on SIGEV_THREAD_ID),
   absolute times, a CPU-time clock, overruns; and what siginfo says for
   kill, sigqueue, a timer, a child's exit and a fault, through a handler,
   sigtimedwait and signalfd. Prints "timertest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/timerfd.h>
#include <stdint.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("timertest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static volatile int hits, last_code, last_overrun;
static volatile void *last_ptr;
static volatile int last_signo;

static void on_timer(int sig, siginfo_t *si, void *uc)
{
    (void)uc;
    hits++;
    last_signo = sig;
    last_code = si->si_code;
    last_ptr = si->si_value.sival_ptr;
    last_overrun = si->si_overrun;
}

static sigjmp_buf fault_jmp;
static void *volatile fault_addr;
static volatile int fault_code;

static void on_segv(int sig, siginfo_t *si, void *uc)
{
    (void)sig;
    (void)uc;
    fault_addr = si->si_addr;
    fault_code = si->si_code;
    siglongjmp(fault_jmp, 1);
}

static void wait_hits(int n, int ms)
{
    for (int i = 0; i < ms && hits < n; i++)
        usleep(1000);
}

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int thread_runs;
static void *thread_value;

static void on_thread(union sigval v)
{
    pthread_mutex_lock(&mu);
    thread_runs++;
    thread_value = v.sival_ptr;
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&mu);
}

static long now_ms(clockid_t c)
{
    struct timespec ts;
    clock_gettime(c, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* a timed sleep's end comes when it says, a busy process beside it or
   not: the sleeper runs at once, not when the busy one's slice is used up
   (it overslept a whole tick, 10 ms, on one CPU: LTP's clock_nanosleep02
   and epoll_wait02 under load, K2) */
static volatile int spin_stop;
static void *spinner(void *a)
{
    (void)a;
    while (!spin_stop)
        ;
    return 0;
}

static long long mono_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000LL + t.tv_nsec / 1000;
}

static int cmp_ll(const void *a, const void *b)
{
    long long x = *(const long long *)a, y = *(const long long *)b;
    return x < y ? -1 : x > y;
}

static void sleep_beside_busy(void)
{
    pthread_t th;
    check("spinner", pthread_create(&th, 0, spinner, 0) == 0);
    long long over[40];
    for (int i = 0; i < 40; i++) {
        struct timespec r = { 0, 1000000 };
        long long t0 = mono_us();
        clock_nanosleep(CLOCK_MONOTONIC, 0, &r, 0);
        over[i] = mono_us() - t0 - 1000;
    }
    spin_stop = 1;
    pthread_join(th, 0);
    qsort(over, 40, sizeof over[0], cmp_ll);
    if (over[20] >= 3000)
        printf("timertest: 1 ms sleeps beside a busy thread: median %lld us over\n", over[20]);
    check("sleep beside a busy thread ends on time", over[20] < 3000);
}

int main(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_timer;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGRTMIN, &sa, 0);
    sigaction(SIGALRM, &sa, 0);
    sigaction(SIGUSR1, &sa, 0);

    /* a periodic timer with a signal and a value */
    static int cookie;
    struct sigevent ev;
    memset(&ev, 0, sizeof ev);
    ev.sigev_notify = SIGEV_SIGNAL;
    ev.sigev_signo = SIGRTMIN;
    ev.sigev_value.sival_ptr = &cookie;
    timer_t t1;
    check("create", timer_create(CLOCK_MONOTONIC, &ev, &t1) == 0);
    struct itimerspec its = { { 0, 20000000 }, { 0, 20000000 } };
    long t0 = now_ms(CLOCK_MONOTONIC);
    check("settime", timer_settime(t1, 0, &its, 0) == 0);
    wait_hits(5, 2000);
    long took = now_ms(CLOCK_MONOTONIC) - t0;
    check("five expiries", hits >= 5);
    check("not early", took >= 100);
    check("SI_TIMER", last_code == SI_TIMER && last_signo == SIGRTMIN);
    check("the value", last_ptr == &cookie);
    struct itimerspec got;
    check("gettime", timer_gettime(t1, &got) == 0 && got.it_interval.tv_nsec == 20000000 &&
                     got.it_value.tv_sec == 0 && got.it_value.tv_nsec > 0 &&
                     got.it_value.tv_nsec <= 30000000);
    struct itimerspec zero = { { 0, 0 }, { 0, 0 } };
    check("disarm", timer_settime(t1, 0, &zero, &got) == 0 && got.it_interval.tv_nsec == 20000000);
    int h = hits;
    usleep(60000);
    check("disarmed stays quiet", hits == h);
    check("delete", timer_delete(t1) == 0);
    check("deleted", timer_gettime(t1, &got) == -1 && errno == EINVAL);

    /* the default: SIGALRM, once */
    timer_t t2;
    hits = 0;
    check("create default", timer_create(CLOCK_REALTIME, 0, &t2) == 0);
    struct itimerspec once = { { 0, 0 }, { 0, 30000000 } };
    check("arm once", timer_settime(t2, 0, &once, 0) == 0);
    wait_hits(1, 1000);
    usleep(60000);
    check("SIGALRM once", hits == 1 && last_signo == SIGALRM && last_code == SI_TIMER);
    check("once: disarmed", timer_gettime(t2, &got) == 0 && got.it_value.tv_sec == 0 &&
                            got.it_value.tv_nsec == 0);

    /* absolute, on the time of day */
    struct timespec rt;
    clock_gettime(CLOCK_REALTIME, &rt);
    rt.tv_nsec += 50000000;
    if (rt.tv_nsec >= 1000000000) {
        rt.tv_nsec -= 1000000000;
        rt.tv_sec++;
    }
    struct itimerspec abs = { { 0, 0 }, rt };
    hits = 0;
    check("absolute", timer_settime(t2, TIMER_ABSTIME, &abs, 0) == 0);
    wait_hits(1, 1000);
    struct timespec after;
    clock_gettime(CLOCK_REALTIME, &after);
    check("absolute fired", hits == 1);
    check("absolute not early", after.tv_sec > rt.tv_sec ||
                                (after.tv_sec == rt.tv_sec && after.tv_nsec >= rt.tv_nsec));
    timer_delete(t2);

    /* SIGEV_NONE: it runs, and says so, but signals nothing */
    timer_t t3;
    ev.sigev_notify = SIGEV_NONE;
    hits = 0;
    check("create none", timer_create(CLOCK_MONOTONIC, &ev, &t3) == 0);
    struct itimerspec sec = { { 0, 0 }, { 1, 0 } };
    timer_settime(t3, 0, &sec, 0);
    usleep(100000);
    check("none counts down", timer_gettime(t3, &got) == 0 && got.it_value.tv_sec == 0 &&
                              got.it_value.tv_nsec > 0 && got.it_value.tv_nsec < 950000000);
    timer_delete(t3);
    check("none: no signal", hits == 0);

    /* overruns: the signal blocked while the timer runs on */
    sigset_t rtset;
    sigemptyset(&rtset);
    sigaddset(&rtset, SIGRTMIN);
    sigprocmask(SIG_BLOCK, &rtset, 0);
    ev.sigev_notify = SIGEV_SIGNAL;
    timer_t t4;
    check("create overrun", timer_create(CLOCK_MONOTONIC, &ev, &t4) == 0);
    struct itimerspec fast = { { 0, 10000000 }, { 0, 10000000 } };
    timer_settime(t4, 0, &fast, 0);
    usleep(120000);
    siginfo_t si;
    struct timespec z = { 1, 0 };
    check("sigtimedwait", sigtimedwait(&rtset, &si, &z) == SIGRTMIN);
    check("sigtimedwait code", si.si_code == SI_TIMER && si.si_value.sival_ptr == &cookie);
    check("overrun", si.si_overrun >= 5);
    check("getoverrun", timer_getoverrun(t4) == si.si_overrun);
    timer_delete(t4);
    sigprocmask(SIG_UNBLOCK, &rtset, 0);

    /* CPU time: fires after the process has used 50 ms */
    timer_t t5;
    ev.sigev_value.sival_int = 5;
    hits = 0;
    check("create cputime", timer_create(CLOCK_PROCESS_CPUTIME_ID, &ev, &t5) == 0);
    struct itimerspec cpu = { { 0, 0 }, { 0, 50000000 } };
    long c0 = now_ms(CLOCK_PROCESS_CPUTIME_ID);     /* (before it is set: a stalled virtual CPU's time counts too) */
    timer_settime(t5, 0, &cpu, 0);
    volatile unsigned long x = 0;
    while (!hits && now_ms(CLOCK_PROCESS_CPUTIME_ID) - c0 < 2000)
        x++;
    check("cputime fired", hits == 1);
    check("cputime not early", now_ms(CLOCK_PROCESS_CPUTIME_ID) - c0 >= 40);
    timer_delete(t5);
    clockid_t mine;
    struct timespec cts;
    check("getcpuclockid", clock_getcpuclockid(getpid(), &mine) == 0 &&
                           clock_gettime(mine, &cts) == 0 && cts.tv_sec * 1000 + cts.tv_nsec / 1000000 >= 40);
    check("thread cpu clock", pthread_getcpuclockid(pthread_self(), &mine) == 0 &&
                              clock_gettime(mine, &cts) == 0);
    check("no such clock", clock_gettime(42, &cts) == -1 && errno == EINVAL);

    /* SIGEV_THREAD: the C library's thread runs the function */
    timer_t t6;
    struct sigevent tev;
    memset(&tev, 0, sizeof tev);
    tev.sigev_notify = SIGEV_THREAD;
    tev.sigev_notify_function = on_thread;
    tev.sigev_value.sival_ptr = &cookie;
    check("create thread", timer_create(CLOCK_MONOTONIC, &tev, &t6) == 0);
    struct itimerspec th = { { 0, 0 }, { 0, 20000000 } };
    timer_settime(t6, 0, &th, 0);
    pthread_mutex_lock(&mu);
    struct timespec dl;
    clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_sec += 2;
    int waited = 0;
    long w0 = now_ms(CLOCK_MONOTONIC);
    while (!thread_runs)
        if ((waited = pthread_cond_timedwait(&cv, &mu, &dl)) != 0)
            break;
    w0 = now_ms(CLOCK_MONOTONIC) - w0;
    int runs = thread_runs;
    pthread_mutex_unlock(&mu);
    if (runs != 1)
        printf("timertest: %d runs; waited %ld ms: %d\n", runs, w0, waited);
    check("thread ran", runs == 1 && thread_value == &cookie);
    timer_delete(t6);

    /* the kernel refuses what it does not know */
    timer_t tx;
    check("bad clock", timer_create(42, 0, &tx) == -1 && errno == EINVAL);
    check("bad id", syscall(SYS_timer_delete, 31) == -1 && errno == EINVAL);
    struct sigevent badev;
    memset(&badev, 0, sizeof badev);
    badev.sigev_notify = SIGEV_SIGNAL;
    badev.sigev_signo = 99;
    check("bad signal", timer_create(CLOCK_MONOTONIC, &badev, &tx) == -1 && errno == EINVAL);

    /* siginfo of kill and sigqueue */
    hits = 0;
    kill(getpid(), SIGUSR1);
    check("kill SI_USER", hits == 1 && last_code == SI_USER);
    union sigval sv = { .sival_int = 77 };
    sigqueue(getpid(), SIGRTMIN, sv);
    check("sigqueue SI_QUEUE", hits == 2 && last_code == SI_QUEUE && ((union sigval){ .sival_ptr = (void *)last_ptr }).sival_int == 77);
    sigset_t u1;
    sigemptyset(&u1);
    sigaddset(&u1, SIGUSR1);
    sigprocmask(SIG_BLOCK, &u1, 0);
    raise(SIGUSR1);                     /* tgkill: SI_USER on Linux 7 */
    check("tkill", sigtimedwait(&u1, &si, &z) == SIGUSR1 && si.si_code == SI_USER &&
                   si.si_pid == getpid() && si.si_uid == getuid());

    /* through signalfd */
    int sfd = signalfd(-1, &u1, 0);
    check("signalfd", sfd >= 0);
    sv.sival_int = 1234;
    sigqueue(getpid(), SIGUSR1, sv);
    struct signalfd_siginfo ssi;
    check("signalfd read", read(sfd, &ssi, sizeof ssi) == sizeof ssi);
    check("signalfd facts", ssi.ssi_signo == SIGUSR1 && ssi.ssi_code == SI_QUEUE &&
                            ssi.ssi_int == 1234 && ssi.ssi_pid == (uint32_t)getpid());
    close(sfd);

    /* a child's exit, through sigtimedwait */
    sigset_t ch;
    sigemptyset(&ch);
    sigaddset(&ch, SIGCHLD);
    sigprocmask(SIG_BLOCK, &ch, 0);
    pid_t c = fork();
    if (c == 0)
        _exit(7);
    check("SIGCHLD", sigtimedwait(&ch, &si, &z) == SIGCHLD);
    check("CLD_EXITED", si.si_code == CLD_EXITED && si.si_pid == c && si.si_status == 7);
    waitpid(c, 0, 0);
    c = fork();
    if (c == 0) {
        pause();
        _exit(0);
    }
    usleep(10000);
    kill(c, SIGTERM);
    check("SIGCHLD 2", sigtimedwait(&ch, &si, &z) == SIGCHLD);
    check("CLD_KILLED", si.si_code == CLD_KILLED && si.si_pid == c && si.si_status == SIGTERM);
    waitpid(c, 0, 0);

    /* only to oneself may one pretend to be the kernel */
    c = fork();
    if (c == 0) {
        pause();
        _exit(0);
    }
    siginfo_t fake;
    memset(&fake, 0, sizeof fake);
    fake.si_code = SI_USER;
    check("queueinfo EPERM", syscall(SYS_rt_sigqueueinfo, c, SIGTERM, &fake) == -1 && errno == EPERM);
    fake.si_code = SI_QUEUE;
    check("queueinfo SI_QUEUE", syscall(SYS_rt_sigqueueinfo, c, SIGTERM, &fake) == 0);
    waitpid(c, 0, 0);

    /* a fault: where */
    struct sigaction sv2;
    memset(&sv2, 0, sizeof sv2);
    sv2.sa_sigaction = on_segv;
    sv2.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGSEGV, &sv2, 0);
#ifdef __s390x__                        /* (the CPU tells the page only) */
#define FAULT_AT 0x1000
#else
#define FAULT_AT 0x1238
#endif
    volatile int *nowhere = (int *)0x1238;
    if (!sigsetjmp(fault_jmp, 1))
        *nowhere = 1;
    check("fault address", fault_addr == (void *)FAULT_AT);
    check("SEGV_MAPERR", fault_code == SEGV_MAPERR);

    /* an absolute time long past with a short interval: the intervals
       since are overruns, at most INT_MAX (LTP's timer_settime03); read
       back, a 50 ms timer says at most 50 ms (timer_settime01) */
    {
        sigset_t ss;
        sigemptyset(&ss);
        sigaddset(&ss, SIGUSR2);
        sigprocmask(SIG_BLOCK, &ss, 0);
        struct sigevent ev = { .sigev_notify = SIGEV_SIGNAL, .sigev_signo = SIGUSR2 };
        timer_t tm;
        check("timer for overruns", timer_create(CLOCK_REALTIME, &ev, &tm) == 0);
        struct itimerspec it = { 0 };
        clock_gettime(CLOCK_REALTIME, &it.it_value);
        it.it_value.tv_sec -= 100000;   /* (a day and more ago, an interval of 1 us: 10^11 intervals) */
        it.it_interval.tv_nsec = 1000;
        check("absolute, long past", timer_settime(tm, TIMER_ABSTIME, &it, 0) == 0);
        siginfo_t si;
        struct timespec two = { 2, 0 };
        check("its signal", sigtimedwait(&ss, &si, &two) == SIGUSR2);
        check("overruns capped at INT_MAX", timer_getoverrun(tm) == 0x7FFFFFFF);
        struct itimerspec one = { .it_value = { 0, 50000000 } }, got;
        timer_settime(tm, 0, &one, 0);
        check("read back at most 50 ms", timer_gettime(tm, &got) == 0 && got.it_value.tv_sec == 0 &&
              got.it_value.tv_nsec > 0 && got.it_value.tv_nsec <= 50000000);
        check("no new value: EINVAL", syscall(SYS_timer_settime, 0, 0, NULL, NULL) == -1 && errno == EINVAL);
        timer_delete(tm);
        sigprocmask(SIG_UNBLOCK, &ss, 0);
    }
    {   /* absolute at INT64_MAX seconds (systemd's CANCEL_ON_SET timerfd): never due; the
           time left was an overflow once, the timer due at once, systemd in a loop */
        int tf = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK);
        struct itimerspec far = { .it_value = { sizeof(time_t) == 8 ? (time_t)INT64_MAX : INT32_MAX, 0 } };
        check("timerfd at INT64_MAX s", tf >= 0 &&
              timerfd_settime(tf, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &far, 0) == 0);
        usleep(50000);
        uint64_t exp;
        errno = 0;
        check("not due", read(tf, &exp, sizeof exp) == -1 && errno == EAGAIN);
        close(tf);
        sigset_t s2;
        sigemptyset(&s2);
        sigaddset(&s2, SIGUSR2);
        sigprocmask(SIG_BLOCK, &s2, 0);
        struct sigevent ev2 = { .sigev_notify = SIGEV_SIGNAL, .sigev_signo = SIGUSR2 };
        timer_t t2;
        check("POSIX timer at INT64_MAX s", timer_create(CLOCK_REALTIME, &ev2, &t2) == 0 &&
              timer_settime(t2, TIMER_ABSTIME, &far, 0) == 0);
        struct timespec fifty = { 0, 50000000 };
        check("not fired", sigtimedwait(&s2, 0, &fifty) == -1 && errno == EAGAIN);
        timer_delete(t2);
        sigprocmask(SIG_UNBLOCK, &s2, 0);
    }
    {                                   /* a negative timeout: EINVAL, never a wait (LTP's pselect02) */
        struct timespec neg = { -1, 0 };
        struct timeval negv = { -1, 0 };
        check("pselect negative timeout", pselect(0, 0, 0, 0, &neg, 0) == -1 && errno == EINVAL);
        check("select negative timeout", select(0, 0, 0, 0, &negv) == -1 && errno == EINVAL);
        check("ppoll negative timeout", ppoll(0, 0, &neg, 0) == -1 && errno == EINVAL);
    }

    sleep_beside_busy();
    if (!bad)
        printf("timertest: ok\n");
    return bad;
}

/* Rainyday thread check: pthread create/join, a mutex and a condition
   variable (futexes), thread-local storage, getpid/gettid, a signal to one
   thread (with tgkill's si_code), fork in a threaded process, setuid in
   a threaded process (glibc signals every thread to change its own ids),
   and exit() from a thread ending the whole process.
   usage: threads */
#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/wait.h>

#define NT    4
#define ITERS 20000

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static long counter;
static int ready;
static __thread int mine;
static volatile sig_atomic_t got_usr1;

static void *worker(void *arg)
{
    mine = (int)(long)arg;
    for (int i = 0; i < ITERS; i++) {
        pthread_mutex_lock(&lock);
        counter++;
        pthread_mutex_unlock(&lock);
    }
    pthread_mutex_lock(&lock);
    while (!ready)
        pthread_cond_wait(&cond, &lock);
    pthread_mutex_unlock(&lock);
    return (void *)(long)(mine * 10);
}

static void on_usr1(int sig)
{
    (void)sig;
    got_usr1 = 1;
}

static void *sleeper(void *arg)
{
    (void)arg;
    while (!got_usr1)
        usleep(1000);
    return (void *)(long)syscall(SYS_gettid);
}

static void *idle(void *arg)
{
    (void)arg;
    usleep(50000);
    return 0;
}

static volatile int usr1_code = 99;

static void on_usr1_info(int sig, siginfo_t *si, void *ctx)
{
    (void)sig;
    (void)ctx;
    usr1_code = si->si_code;
}

static void *napper(void *arg)
{
    (void)arg;
    for (int i = 0; i < 50 && getuid() != 150; i++)
        usleep(20000);          /* in a blocking call when setuid reaches it (not
                                   counting on that call being cut short: glibc's
                                   broadcast signal does, another library's need not) */
    return (void *)(long)getuid();
}

static pid_t sib_main;
static volatile int usr2_hits;
static void on_usr2(int s) { (void)s; usr2_hits++; }

static void *dropper(void *arg)
{
    (void)arg;
    if (syscall(SYS_setresuid, 150, 150, 150) != 0)
        return (void *)1L;
    if (syscall(SYS_tgkill, getpid(), sib_main, SIGUSR2) != 0)
        return (void *)2L;
    for (int i = 0; i < 100 && !usr2_hits; i++)
        usleep(10000);
    return 0;
}

static void *exiter(void *arg)
{
    (void)arg;
    usleep(20000);
    exit(7);                    /* the whole process, with status 7 */
}

static void *lone_sleeper(void *arg)
{
    (void)!write((int)(long)arg, "u", 1);
    for (;;)
        pause();
    return 0;
}

int main(void)
{
    int fails = 0;
    pthread_t t[NT];
    for (long i = 0; i < NT; i++)
        if (pthread_create(&t[i], 0, worker, (void *)(i + 1))) {
            printf("threads: pthread_create FAIL\n");
            return 1;
        }
    usleep(50000);
    pthread_mutex_lock(&lock);
    ready = 1;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
    long sum = 0;
    for (int i = 0; i < NT; i++) {
        void *r;
        pthread_join(t[i], &r);
        sum += (long)r;
    }
    printf("threads: counter %ld (want %d), join sum %ld (want 100)\n", counter, NT * ITERS, sum);
    fails += counter != NT * ITERS || sum != 100;

    /* a signal aimed at one thread */
    signal(SIGUSR1, on_usr1);
    pthread_t s;
    pthread_create(&s, 0, sleeper, 0);
    usleep(20000);
    pthread_kill(s, SIGUSR1);
    void *tid;
    pthread_join(s, &tid);
    printf("threads: pid %d, a thread's tid %ld differs: %s\n", (int)getpid(), (long)tid,
           (long)tid != getpid() ? "yes" : "NO");
    fails += (long)tid == getpid() || !got_usr1;

    /* fork with threads around: the child has only the calling thread */
    pthread_create(&s, 0, idle, 0);
    fflush(stdout);
    int pid = fork();
    if (pid == 0)
        _exit(counter == NT * ITERS ? 3 : 4);
    int st;
    waitpid(pid, &st, 0);
    pthread_join(s, 0);
    printf("threads: fork child status %d (want 3)\n", WEXITSTATUS(st));
    fails += !WIFEXITED(st) || WEXITSTATUS(st) != 3;

    /* tgkill's signal says SI_TKILL, kill's SI_USER */
    struct sigaction sa = { 0 };
    sa.sa_sigaction = on_usr1_info;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR1, &sa, 0);
    syscall(SYS_tgkill, getpid(), syscall(SYS_gettid), SIGUSR1);
    int tk = usr1_code;
    kill(getpid(), SIGUSR1);
    printf("threads: si_code tgkill %d (want %d), kill %d (want %d)\n", tk, SI_TKILL, usr1_code, SI_USER);
    fails += tk != SI_TKILL || usr1_code != SI_USER;

    /* setuid with another thread asleep: both threads change (in a child,
       which may take a second at most) */
    fflush(stdout);
    pid = fork();
    if (pid == 0) {
        pthread_t n;
        pthread_create(&n, 0, napper, 0);
        usleep(20000);
        alarm(2);
        if (setuid(150) != 0)
            _exit(5);
        void *u;
        pthread_join(n, &u);
        _exit(getuid() == 150 && (long)u == 150 ? 3 : 6);
    }
    waitpid(pid, &st, 0);
    printf("threads: setuid with threads: status %d (want 3)\n",
           WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st));
    fails += !WIFEXITED(st) || WEXITSTATUS(st) != 3;

    /* a thread that dropped its uid by the raw system call (credentials are
       per thread: the others stay root) still signals a sibling (Linux's
       same thread group, whatever the credentials) */
    fflush(stdout);
    pid = fork();
    if (pid == 0) {
        sib_main = (pid_t)syscall(SYS_gettid);
        signal(SIGUSR2, on_usr2);
        pthread_t d;
        pthread_create(&d, 0, dropper, 0);
        void *r;
        pthread_join(d, &r);
        _exit((long)r == 0 && usr2_hits == 1 && getuid() == 0 ? 3 : 4 + (int)(long)r);
    }
    waitpid(pid, &st, 0);
    printf("threads: a dropped thread signals its root sibling: status %d (want 3)\n",
           WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st));
    fails += !WIFEXITED(st) || WEXITSTATUS(st) != 3;

    /* exit() in a thread ends the process; its parent sees the status */
    fflush(stdout);
    pid = fork();
    if (pid == 0) {
        pthread_t e;
        pthread_create(&e, 0, exiter, 0);
        for (;;)
            pause();
    }
    waitpid(pid, &st, 0);
    printf("threads: exit from a thread: status %d (want 7)\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    fails += !WIFEXITED(st) || WEXITSTATUS(st) != 7;

    /* the main thread ends alone (pthread_exit); the process lives on in its other thread, and a kill of its
       pid still reaches that one (the leader a zombie meanwhile, as on Linux) */
    fflush(stdout);
    int pp[2];
    if (pipe(pp))
        return 1;
    pid = fork();
    if (pid == 0) {
        pthread_t e;
        close(pp[0]);
        pthread_create(&e, 0, lone_sleeper, (void *)(long)pp[1]);
        pthread_exit(0);
    }
    close(pp[1]);
    char b;
    int up = read(pp[0], &b, 1) == 1;   /* (the sleeper is there) */
    usleep(100000);                     /* (and the main thread gone) */
    int kr = kill(pid, SIGKILL);
    waitpid(pid, &st, 0);
    close(pp[0]);
    printf("threads: main thread gone, killed: up %d kill %d signal %d (want 1 0 9)\n", up, kr,
           WIFSIGNALED(st) ? WTERMSIG(st) : -1);
    fails += !up || kr || !WIFSIGNALED(st) || WTERMSIG(st) != SIGKILL;

    printf("threads: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}

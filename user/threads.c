/* Gibux thread check: pthread create/join, a mutex and a condition
   variable (futexes), thread-local storage, getpid/gettid, a signal to one
   thread, fork in a threaded process, and exit() from a thread ending the
   whole process.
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

static void *exiter(void *arg)
{
    (void)arg;
    usleep(20000);
    exit(7);                    /* the whole process, with status 7 */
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

    printf("threads: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}

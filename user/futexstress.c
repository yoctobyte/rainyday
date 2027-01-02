/* futexstress (0192): many threads on contended pthread mutexes, condition
   variables and a futex_waitv, long enough that a lost wakeup shows as a
   hang (nothing done for a minute: FAIL; a slow machine only takes long) and a double one as a wrong count. glibc's mutexes
   and condvars wake with FUTEX_WAKE_PRIVATE: with CONFIG_BIGLOCK=n those
   run without the big lock, against waiters that sleep under it. */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/futex.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define ROUNDS 20000

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static long counter;
static int nthreads;

static void *adder(void *a)
{
    (void)a;
    for (int i = 0; i < ROUNDS; i++) {
        pthread_mutex_lock(&mu);
        counter++;
        if ((i & 63) == 0)
            sched_yield();              /* (held across a switch now and then: real contention) */
        pthread_mutex_unlock(&mu);
    }
    return 0;
}

/* a ring of threads passing one token by condition variable */
static pthread_mutex_t rmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t rcv = PTHREAD_COND_INITIALIZER;
static int turn, passes;

static void *ringer(void *a)
{
    int me = (int)(intptr_t)a;
    for (int i = 0; i < ROUNDS / 4; i++) {
        pthread_mutex_lock(&rmu);
        while (turn != me)
            pthread_cond_wait(&rcv, &rmu);
        turn = (turn + 1) % nthreads;
        passes++;
        pthread_cond_broadcast(&rcv);
        pthread_mutex_unlock(&rmu);
    }
    return 0;
}

/* raw futex ping-pong: a word flipped between two threads, each waking the other */
static volatile uint32_t word;
static volatile long pongs;

static long fx(volatile uint32_t *w, int op, uint32_t v)
{
    return syscall(SYS_futex, w, op, v, 0, 0, 0);
}

static void *ponger(void *a)
{
    uint32_t mine = (uint32_t)(intptr_t)a;
    for (int i = 0; i < ROUNDS; i++) {
        while (__atomic_load_n(&word, __ATOMIC_ACQUIRE) != mine)
            fx(&word, FUTEX_WAIT_PRIVATE, mine ^ 1);
        __atomic_store_n(&word, mine ^ 1, __ATOMIC_RELEASE);
        fx(&word, FUTEX_WAKE_PRIVATE, 1);
        __atomic_fetch_add(&pongs, 1, __ATOMIC_RELAXED);
    }
    return 0;
}

static void on_alarm(int s)
{
    (void)s;
    static long was = -1;
    long c = __atomic_load_n(&counter, __ATOMIC_RELAXED), now = c + __atomic_load_n(&passes, __ATOMIC_RELAXED) + pongs;
    if (now != was) {
        was = now;
        alarm(60);
        return;
    }
    static const char m[3][64] = { "futexstress: FAIL a hang (a lost wakeup?) in the mutex\n",
                                   "futexstress: FAIL a hang (a lost wakeup?) in the condvar\n",
                                   "futexstress: FAIL a hang (a lost wakeup?) in the ping-pong\n" };
    const char *w = m[pongs ? 2 : c == (long)nthreads * ROUNDS ? 1 : 0];
    if (pongs == 0 && passes == nthreads * (ROUNDS / 4))
        w = m[2];
    _exit(write(1, w, strlen(w)) > 0 ? 1 : 2);
}

int main(void)
{
    signal(SIGALRM, on_alarm);
    alarm(60);
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    nthreads = (int)(ncpu < 2 ? 4 : 2 * ncpu);
    if (nthreads > 32)
        nthreads = 32;
    pthread_t t[32];
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int i = 0; i < nthreads; i++)
        pthread_create(&t[i], 0, adder, 0);
    for (int i = 0; i < nthreads; i++)
        pthread_join(t[i], 0);
    int fails = 0;
    if (counter != (long)nthreads * ROUNDS) {
        printf("futexstress: FAIL mutex: %ld, not %ld\n", counter, (long)nthreads * ROUNDS);
        fails++;
    }
    for (int i = 0; i < nthreads; i++)
        pthread_create(&t[i], 0, ringer, (void *)(intptr_t)i);
    for (int i = 0; i < nthreads; i++)
        pthread_join(t[i], 0);
    if (passes != nthreads * (ROUNDS / 4)) {
        printf("futexstress: FAIL condvar ring: %d passes, not %d\n", passes, nthreads * (ROUNDS / 4));
        fails++;
    }
    for (int i = 0; i < 2; i++)
        pthread_create(&t[i], 0, ponger, (void *)(intptr_t)i);
    for (int i = 0; i < 2; i++)
        pthread_join(t[i], 0);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double s = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    printf("futexstress: %d threads, %ld CPUs, %.2f s\n", nthreads, ncpu, s);
    if (!fails)
        printf("futexstress: ok\n");
    return fails != 0;
}

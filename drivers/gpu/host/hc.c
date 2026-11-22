/* drivers/gpu: the hypercalls on glibc (host/hc.h) */
#define _GNU_SOURCE
#include "hc.h"
#include <errno.h>
#include <linux/futex.h>
#include <malloc.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

void *hc_malloc(size_t n) { return malloc(n ? n : 1); }
void *hc_realloc(void *p, size_t n) { return realloc(p, n ? n : 1); }
void hc_free(void *p) { free(p); }
size_t hc_usable(const void *p) { return p ? malloc_usable_size((void *)p) : 0; }

void *hc_aligned(size_t align, size_t n)
{
    void *p = 0;
    if (align < sizeof(void *))
        align = sizeof(void *);
    return posix_memalign(&p, align, n ? n : 1) == 0 ? p : 0;
}

struct start { void (*fn)(void *); void *arg; };

static void *trampoline(void *a)
{
    struct start s = *(struct start *)a;
    free(a);
    s.fn(s.arg);
    return 0;
}

int hc_thread(void (*fn)(void *), void *arg)
{
    struct start *s = malloc(sizeof *s);
    pthread_t t;
    pthread_attr_t at;
    if (!s)
        return -1;
    s->fn = fn;
    s->arg = arg;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 1 << 20);
    int r = pthread_create(&t, &at, trampoline, s);
    pthread_attr_destroy(&at);
    if (r) {
        free(s);
        return -1;
    }
    return 0;
}

void hc_yield(void) { sched_yield(); }

int hc_ncpus(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n < 1 ? 1 : n > 64 ? 64 : (int)n;
}

int hc_wait(volatile int *addr, int val, long long timeout_ns)
{
    struct timespec ts, *tp = 0;
    if (timeout_ns >= 0) {
        ts.tv_sec = timeout_ns / 1000000000;
        ts.tv_nsec = timeout_ns % 1000000000;
        tp = &ts;
    }
    long r = syscall(SYS_futex, addr, FUTEX_WAIT_PRIVATE, val, tp, 0, 0);
    return r < 0 && errno == ETIMEDOUT ? 1 : 0;
}

void hc_wake(volatile int *addr, int n)
{
    syscall(SYS_futex, addr, FUTEX_WAKE_PRIVATE, n < 0 ? 0x7FFFFFFF : n, 0, 0, 0);
}

long long hc_now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000000 + t.tv_nsec;
}

long long hc_realtime_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (long long)t.tv_sec * 1000000000 + t.tv_nsec;
}

void hc_write(const char *s, size_t n)
{
    while (n) {
        ssize_t k = write(2, s, n);
        if (k <= 0)
            return;
        s += k;
        n -= (size_t)k;
    }
}

void hc_panic(const char *msg)
{
    fprintf(stderr, "drm: panic: %s\n", msg);
    abort();
}

const char *hc_getenv(const char *name) { return getenv(name); }

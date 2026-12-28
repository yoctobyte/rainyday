/* sleeptest: fine timeouts (ticket 0087). With HZ 100 and deadlines kept
   in ticks a 10 us nanosleep took 20 ms (i915's GMBUS waits, an EDID read
   took seconds). Each kind of timed wait asked for a short time: never
   shorter than asked, and the quickest quarter over by no more than SLACK
   on average (a crowded host adds its own turns to the others; ticks
   would add theirs to every one). */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <linux/futex.h>
#include <sys/epoll.h>
#include <sys/select.h>
#include <sys/syscall.h>

#define SLACK_NS 2000000                /* (generous; was 10-20 ms) */
#define ROUNDS 20

static int failed;

static uint64_t now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

enum { NANOSLEEP, ABSSLEEP, FUTEX, POLL, PPOLL, SELECT, EPOLL, SIGWAIT, KINDS };
static const char *const names[KINDS] = { "nanosleep", "clock_nanosleep abs", "futex wait", "poll",
                                          "ppoll", "select", "epoll_wait", "sigtimedwait" };

static void wait_once(int kind, uint64_t ns, int ep)
{
    struct timespec ts = { (time_t)(ns / 1000000000u), (long)(ns % 1000000000u) };
    int never = 0;
    switch (kind) {
    case NANOSLEEP:
        nanosleep(&ts, 0);
        break;
    case ABSSLEEP: {
        struct timespec at;
        clock_gettime(CLOCK_MONOTONIC, &at);
        at.tv_nsec += (long)ns;
        while (at.tv_nsec >= 1000000000) {
            at.tv_nsec -= 1000000000;
            at.tv_sec++;
        }
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at, 0) == EINTR)
            ;
        break;
    }
    case FUTEX:
        syscall(SYS_futex, &never, FUTEX_WAIT_PRIVATE, 0, &ts, 0, 0);
        break;
    case POLL:
        poll(0, 0, (int)(ns / 1000000u));
        break;
    case PPOLL:
        ppoll(0, 0, &ts, 0);
        break;
    case SELECT: {
        struct timeval tv = { (time_t)(ns / 1000000000u), (long)(ns % 1000000000u / 1000) };
        select(0, 0, 0, 0, &tv);
        break;
    }
    case EPOLL: {
        struct epoll_event e;
        epoll_wait(ep, &e, 1, (int)(ns / 1000000u));
        break;
    }
    case SIGWAIT: {
        sigset_t s;
        sigemptyset(&s);
        sigaddset(&s, SIGUSR2);
        sigtimedwait(&s, 0, &ts);
        break;
    }
    }
}

int main(void)
{
    int ep = epoll_create1(0);
    sigset_t s;
    sigemptyset(&s);
    sigaddset(&s, SIGUSR2);
    sigprocmask(SIG_BLOCK, &s, 0);
    static const uint64_t asks[] = { 10000, 100000, 1000000, 3000000 };
    for (int kind = 0; kind < KINDS; kind++)
        for (unsigned a = 0; a < sizeof asks / sizeof asks[0]; a++) {
            uint64_t ns = asks[a];
            if ((kind == POLL || kind == EPOLL) && ns < 1000000)
                continue;               /* (milliseconds only) */
            uint64_t total = 0, shortest, took[ROUNDS];
            for (int r = 0; r < ROUNDS; r++) {
                uint64_t t0 = now();
                wait_once(kind, ns, ep);
                uint64_t d = now() - t0;
                int k = r;
                for (; k > 0 && took[k - 1] > d; k--)
                    took[k] = took[k - 1];
                took[k] = d;            /* (in order) */
            }
            shortest = took[0];
            for (int r = 0; r < ROUNDS / 4; r++)
                total += took[r];
            uint64_t mean = total / (ROUNDS / 4);
            int bad = shortest < ns || mean > ns + SLACK_NS;
            printf("sleeptest: %-20s %7llu us asked: %7llu us mean, %7llu shortest%s\n", names[kind],
                   (unsigned long long)ns / 1000, (unsigned long long)mean / 1000,
                   (unsigned long long)shortest / 1000, bad ? "  FAIL" : "");
            failed |= bad;
        }
    printf(failed ? "sleeptest: FAIL\n" : "sleeptest: ok\n");
    return failed;
}

/* Rainyday: the kernel's own self-tests, at boot (ktest=NAME on the
   command line), once init runs: kernel threads (ticket 0068), and the
   primitives built on them. Each prints "ktest: NAME ok" or what failed
   (but hang, for a hardware watchdog). */
#include <stdint.h>
#include "ktest.h"
#include "proc.h"
#include "mm.h"
#include "errno.h"
#include "kprintf.h"
#include "lib/string.h"
#include "rtos.h"
#include "asm/setup.h"

static const char *which;

void ktest_param(const char *name)
{
    which = name;
}

/* two threads hand a count back and forth by sleep and wakeup */
static volatile int turn, rounds_a, rounds_b;
static struct proc *ta, *tb;

static void ping(void *arg)
{
    int me = (int)(unsigned long)arg;
    for (int i = 0; i < 100; i++) {
        while (turn != me)
            sleep_nointr((void *)&turn);
        if (me == 0)
            rounds_a++;
        else
            rounds_b++;
        turn = !me;
        wakeup((void *)&turn);
    }
    if (me == 1) {
        int killed = signal_send(ta, SIGKILL);
        kprintf("ktest: kthread %s (%d and %d rounds, a signal: %d)\n",
                rounds_a == 100 && rounds_b == 100 && killed == -ESRCH ? "ok" : "FAILED", rounds_a, rounds_b,
                killed);
    }
}

/* ---- rtos.c's primitives ---- */
static struct rtos_sem *sem;
static struct rtos_mutex *mtx;
static struct rtos_queue *q;
static struct rtos_events *ev;
static volatile int helper_step, helper_got, one_shots, periodic_runs;
static int bad, nap;                    /* (nap: a channel nobody wakes, to sleep a while on) */

#define CHECK(c, what)                                                      \
    do {                                                                    \
        if (!(c)) {                                                         \
            kprintf("ktest: rtos: %s FAILED (line %d)\n", what, __LINE__);  \
            bad++;                                                          \
        }                                                                   \
    } while (0)

static void helper(void *arg)
{
    (void)arg;
    for (int i = 0; i < 3; i++) {       /* 1: three gives, a tick apart */
        sleep_nointr_until(&nap, ticks + 1);
        rtos_sem_give(sem);
    }
    while (helper_step != 1)            /* (until the test holds the mutex) */
        sleep_nointr((void *)&helper_step);
    helper_got = rtos_mutex_lock(mtx, 2);   /* 2: kept out (the test holds it twice) */
    helper_step = 2;
    wakeup((void *)&helper_step);
    helper_got += 10 * rtos_mutex_lock(mtx, RTOS_FOREVER);   /* 3: let in once it is free */
    rtos_mutex_unlock(mtx);
    uint64_t v = 77;                    /* 4: wakes the test's receive */
    sleep_nointr_until(&nap, ticks + 2);
    rtos_queue_send(q, &v, RTOS_FOREVER, 0);
    sleep_nointr_until(&nap, ticks + 2);   /* 5: the events, one bit at a time */
    rtos_events_set(ev, 1);
    sleep_nointr_until(&nap, ticks + 2);
    rtos_events_set(ev, 2);
}

static void one_shot(void *arg)
{
    (void)arg;
    one_shots++;
}

static void periodic(void *arg)
{
    (void)arg;
    periodic_runs++;
}

static void rtos_test(void *arg)
{
    (void)arg;
    sem = rtos_sem_new(3, 0);
    mtx = rtos_mutex_new();
    q = rtos_queue_new(4, 8);
    ev = rtos_events_new();
    CHECK(sem && mtx && q && ev && rtos_start() == 0, "made");
    if (bad)
        goto out;
    kthread_create(helper, 0, "ktest-help", 0);
    for (int i = 0; i < 3; i++)
        CHECK(rtos_sem_take(sem, RTOS_FOREVER) == 1, "semaphore: take (woken by a give)");
    uint64_t t0 = ticks;
    CHECK(rtos_sem_take(sem, 5) == 0 && ticks - t0 >= 5, "semaphore: a timed take times out after its time");
    CHECK(rtos_sem_give(sem) && rtos_sem_give(sem) && rtos_sem_give(sem) && !rtos_sem_give(sem), "semaphore: at its max");
    CHECK(rtos_mutex_lock(mtx, 0) && rtos_mutex_lock(mtx, 0), "mutex: taken twice by its owner");
    helper_step = 1;
    wakeup((void *)&helper_step);
    while (helper_step != 2)
        sleep_nointr((void *)&helper_step);
    CHECK(helper_got == 0, "mutex: another kept out");
    CHECK(rtos_mutex_unlock(mtx) && rtos_mutex_unlock(mtx), "mutex: given back twice");
    uint64_t v, a = 1, b = 2, c = 3, d = 4;
    rtos_queue_recv(q, &v, RTOS_FOREVER);
    CHECK(v == 77, "queue: a waiting receive woken by a send");
    CHECK(helper_got == 10, "mutex: the other let in once free");
    CHECK(rtos_queue_send(q, &b, 0, 0) && rtos_queue_send(q, &c, 0, 0) && rtos_queue_send(q, &a, 0, 1) &&
              rtos_queue_send(q, &d, 0, 0), "queue: four in (one at the front)");
    CHECK(!rtos_queue_send(q, &a, 0, 0) && !rtos_queue_send_isr(q, &a, 0) && rtos_queue_waiting(q) == 4,
          "queue: full");
    for (uint64_t want = 1; want <= 4; want++)
        CHECK(rtos_queue_recv(q, &v, 0) && v == want, "queue: in order");
    CHECK(!rtos_queue_recv(q, &v, 1), "queue: empty");
    int woke = 0;
    CHECK(rtos_queue_send_isr(q, &a, &woke) && woke == 0, "queue: an interrupt's send, nobody waiting");
    rtos_queue_recv(q, &v, 0);
    uint32_t got = rtos_events_wait(ev, 3, 0, 0, RTOS_FOREVER);
    CHECK(got == 1, "events: any of two (the first)");
    got = rtos_events_wait(ev, 3, 1, 1, RTOS_FOREVER);
    CHECK(got == 3 && rtos_events_wait(ev, 3, 0, 0, 0) == 0, "events: all of two, cleared on the way out");
    struct rtos_timer t1, t2;
    rtos_timer_init(&t1, one_shot, 0);
    rtos_timer_init(&t2, periodic, 0);
    rtos_timer_arm_us(&t1, 30000, 0);
    rtos_timer_arm_us(&t2, 20000, 1);
    sleep_nointr_until(&nap, ticks + 21);
    rtos_timer_disarm(&t2);
    int runs = periodic_runs;
    sleep_nointr_until(&nap, ticks + 10);
    CHECK(one_shots == 1, "timer: once");
    CHECK(runs >= 9 && runs <= 11 && periodic_runs == runs, "timer: every 20 ms for 210 ms, then disarmed");
out:
    kprintf("ktest: rtos %s\n", bad ? "FAILED" : "ok");
}

/* ktest=hang (or hangN: N s, up to 3600, e.g. hang90 to let a boot get
   where it fails first; a crash log, ticket 0148, then shows how far it
   got): 10 s after init starts, the kernel stops for good (a
   kernel thread spins holding the big lock, its interrupts masked: no
   process, tick work or other CPU gets anywhere). For a hardware
   watchdog: the machine must reset by itself (sp5100_tco: watchdog=
   seconds later). Only with one running: else nothing would bring the
   machine back. Never "ok": the next boot is the answer. */
static uint64_t hang_chan;
static unsigned hang_secs = 10;
static void hang(void *a)
{
    (void)a;
    sleep_nointr_until(&hang_chan, ticks + (uint64_t)hang_secs * HZ);
    kprintf("ktest: hang: the kernel stops now (a watchdog must reset the machine)\n");
    for (;;)
        __asm__ volatile("" ::: "memory");
}

void ktest_start(void)
{
    if (which && strcmp(which, "rtos") == 0) {
        if (!kthread_create(rtos_test, 0, "ktest-rtos", 0))
            kprintf("ktest: rtos FAILED (not made)\n");
        return;
    }
    if (!which)
        return;
    if (memcmp(which, "hang", 4) == 0 && (which[4] == 0 || (which[4] >= '0' && which[4] <= '9'))) {
        unsigned n = 0;
        for (const char *c = which + 4; *c >= '0' && *c <= '9' && n <= 3600; c++)
            n = n * 10 + (unsigned)(*c - '0');
        if (which[4])
            hang_secs = n > 3600 ? 3600 : n;
        if (!arch_watchdog_running())
            kprintf("ktest: hang not done: no hardware watchdog running (nothing would reset the machine)\n");
        else if (!kthread_create(hang, 0, "ktest-hang", 90))
            kprintf("ktest: hang FAILED (not made)\n");
        return;
    }
    if (strcmp(which, "heapnx") == 0) {
        kprintf("ktest: heapnx %s\n", kpages_nx() ? "ok" : "FAILED (the kernel's large blocks could be run as code, or the CPU has no bit for it)");
        return;
    }
    if (strcmp(which, "kthread") == 0) {
        ta = kthread_create(ping, (void *)0, "ktest-a", 0);
        tb = kthread_create(ping, (void *)1, "ktest-b", 10);
        if (!ta || !tb)
            kprintf("ktest: kthread FAILED (not made)\n");
        return;
    }
    if (!arch_ktest(which))
        kprintf("ktest: no test %s\n", which);
}

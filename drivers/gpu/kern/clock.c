/* drivers/gpu/kern: time and callouts. The uptime clocks are the host's
   monotonic one; ticks and jiffies (plain variables both sides read)
   follow it, kept by one clock thread that also runs the callouts. hz is
   100: the thread wakes at least every tick while it runs (started by
   the first callout or SYSINIT, below).

   A callout runs on the clock thread, its lock (callout_init_mtx and the
   like) held around it; one stopped or reset while its lock was held does
   not run (a generation number, c_cpu here, is checked under the lock).
   callout_drain waits for a running one to finish. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/callout.h>
#include <sys/kthread.h>
#include <sys/time.h>
#include <machine/atomic.h>
#include "../host/hc.h"
#include "kern.h"

int hz = 100;
sbintime_t tick_sbt = SBT_1S / 100;
volatile int ticks;
unsigned long jiffies;
/* uptime is the system's (CLOCK_MONOTONIC: since the machine started),
   not the process's: LinuxKPI's ktime_get is nanouptime, and DRM's vblank
   and flip event times go to clients, which compare them with their own
   CLOCK_MONOTONIC (Weston's repaint loop). boot_ns stays 0. */
static const long long boot_ns;

static void clock_sync(void)
{
    long long ns = hc_now_ns() - boot_ns;
    unsigned long t = (unsigned long)(ns / (1000000000LL / 100));
    jiffies = t;
    ticks = (int)t;
}

/* ---- the clocks ---- */

static void ns2bt(long long ns, struct bintime *bt)
{
    bt->sec = ns / 1000000000LL;
    bt->frac = (uint64_t)(ns % 1000000000LL) * (uint64_t)18446744073ULL;   /* 2^64 / 10^9 */
}

static long long uptime_ns(void)
{
    return hc_now_ns() - boot_ns;
}

void binuptime(struct bintime *bt) { ns2bt(uptime_ns(), bt); }
void getbinuptime(struct bintime *bt) { binuptime(bt); }
void nanouptime(struct timespec *ts) { long long n = uptime_ns(); ts->tv_sec = n / 1000000000; ts->tv_nsec = n % 1000000000; }
void getnanouptime(struct timespec *ts) { nanouptime(ts); }
void microuptime(struct timeval *tv) { long long n = uptime_ns(); tv->tv_sec = n / 1000000000; tv->tv_usec = n % 1000000000 / 1000; }
void getmicrouptime(struct timeval *tv) { microuptime(tv); }
void bintime(struct bintime *bt) { ns2bt(hc_realtime_ns(), bt); }
void nanotime(struct timespec *ts) { long long n = hc_realtime_ns(); ts->tv_sec = n / 1000000000; ts->tv_nsec = n % 1000000000; }
void getnanotime(struct timespec *ts) { nanotime(ts); }
void microtime(struct timeval *tv) { long long n = hc_realtime_ns(); tv->tv_sec = n / 1000000000; tv->tv_usec = n % 1000000000 / 1000; }
void getmicrotime(struct timeval *tv) { microtime(tv); }
volatile time_t time_second, time_uptime;

/* ---- callouts ---- */

static struct mtx cl_lock;              /* the list; (zeroed: usable) */
static LIST_HEAD(, callout) pending = LIST_HEAD_INITIALIZER(pending);
static struct callout *running;
static volatile int cl_word;            /* the clock thread waits on it */
static volatile int done_word;          /* drainers wait on it */
static int started;

static void clock_thread(void *arg);

static void kick(void)
{
    atomic_add_int(&cl_word, 1);
    hc_wake(&cl_word, 1);
}

static void start_clock(void)
{
    if (started)
        return;
    started = 1;
    kthread_add(clock_thread, NULL, NULL, NULL, 0, 0, "clock");
}

void callout_init(struct callout *c, int mpsafe)
{
    memset(c, 0, sizeof *c);
    c->c_lock = mpsafe ? NULL : &Giant.lock_object;
}

void _callout_init_lock(struct callout *c, struct lock_object *lock, int flags)
{
    memset(c, 0, sizeof *c);
    c->c_lock = lock;
    c->c_iflags = flags & (CALLOUT_RETURNUNLOCKED | CALLOUT_SHAREDLOCK);
}

static int cancel(struct callout *c)
{
    c->c_cpu++;                         /* (a run already taken off the list: skipped) */
    if (!(c->c_iflags & CALLOUT_PENDING))
        return 0;
    LIST_REMOVE(c, c_links.le);
    c->c_iflags &= ~CALLOUT_PENDING;
    return 1;
}

int callout_reset_sbt_on(struct callout *c, sbintime_t sbt, sbintime_t prec, callout_func_t *func, void *arg,
                         int cpu, int flags)
{
    (void)prec; (void)cpu;
    start_clock();
    mtx_lock_spin(&cl_lock);
    int was = cancel(c);
    sbintime_t now = sbinuptime();
    c->c_time = (flags & C_ABSOLUTE) ? sbt : now + (sbt > 0 ? sbt : 0);
    c->c_func = func;
    c->c_arg = arg;
    c->c_iflags |= CALLOUT_PENDING;
    c->c_flags |= CALLOUT_ACTIVE;
    LIST_INSERT_HEAD(&pending, c, c_links.le);
    mtx_unlock_spin(&cl_lock);
    kick();
    return was;
}

int callout_schedule(struct callout *c, int to_ticks)
{
    return callout_reset_sbt_on(c, tick_sbt * to_ticks, 0, c->c_func, c->c_arg, 0, C_HARDCLOCK);
}

int callout_schedule_on(struct callout *c, int to_ticks, int cpu)
{
    (void)cpu;
    return callout_schedule(c, to_ticks);
}

int _callout_stop_safe(struct callout *c, int flags)
{
    mtx_lock_spin(&cl_lock);
    int was = cancel(c);
    c->c_flags &= ~CALLOUT_ACTIVE;
    if ((flags & CS_DRAIN) && running == c && bsd_tdx(curthread)->fn != clock_thread)
        while (running == c) {
            int seq = done_word;
            mtx_unlock_spin(&cl_lock);
            hc_wait(&done_word, seq, 10000000);
            mtx_lock_spin(&cl_lock);
        }
    mtx_unlock_spin(&cl_lock);
    return was;
}

void callout_when(sbintime_t sbt, sbintime_t precision, int flags, sbintime_t *res, sbintime_t *prec_res)
{
    *res = (flags & C_ABSOLUTE) ? sbt : sbinuptime() + sbt;
    *prec_res = precision;
}

static void run(struct callout *c, int gen)
{
    struct lock_object *lk = c->c_lock;
    struct lock_class *class = lk ? LOCK_CLASS(lk) : NULL;
    if (lk)
        class->lc_lock(lk, (c->c_iflags & CALLOUT_SHAREDLOCK) ? 1 : 0);
    if (c->c_cpu != gen) {              /* stopped or reset meanwhile, under its lock */
        if (lk)
            class->lc_unlock(lk);
        return;
    }
    c->c_func(c->c_arg);
    if (lk && !(c->c_iflags & CALLOUT_RETURNUNLOCKED))
        class->lc_unlock(lk);
}

static void clock_thread(void *arg)
{
    (void)arg;
    for (;;) {
        clock_sync();
        sbintime_t now = sbinuptime(), next = now + tick_sbt;
        mtx_lock_spin(&cl_lock);
        struct callout *due = NULL;
        LIST_FOREACH(due, &pending, c_links.le)
            if (due->c_time <= now)
                break;
        if (due) {
            LIST_REMOVE(due, c_links.le);
            due->c_iflags &= ~CALLOUT_PENDING;
            running = due;
            int gen = due->c_cpu;
            mtx_unlock_spin(&cl_lock);
            run(due, gen);
            mtx_lock_spin(&cl_lock);
            running = NULL;
            mtx_unlock_spin(&cl_lock);
            atomic_add_int(&done_word, 1);
            hc_wake(&done_word, -1);
            continue;
        }
        struct callout *c;
        LIST_FOREACH(c, &pending, c_links.le)
            if (c->c_time < next)
                next = c->c_time;
        int seq = cl_word;
        mtx_unlock_spin(&cl_lock);
        long long ns = sbttons(next - now);
        hc_wait(&cl_word, seq, ns > 0 ? ns : 0);
    }
}

static void clock_init(void *arg)
{
    (void)arg;
    start_clock();
}
SYSINIT(rainyday_clock, SI_SUB_CLOCKS, SI_ORDER_FIRST, clock_init, NULL);

/* timeval arithmetic (kern_time.c's) */
static void timevalfix(struct timeval *t)
{
    if (t->tv_usec < 0) {
        t->tv_sec--;
        t->tv_usec += 1000000;
    }
    if (t->tv_usec >= 1000000) {
        t->tv_sec++;
        t->tv_usec -= 1000000;
    }
}

void timevaladd(struct timeval *t1, const struct timeval *t2)
{
    t1->tv_sec += t2->tv_sec;
    t1->tv_usec += t2->tv_usec;
    timevalfix(t1);
}

void timevalsub(struct timeval *t1, const struct timeval *t2)
{
    t1->tv_sec -= t2->tv_sec;
    t1->tv_usec -= t2->tv_usec;
    timevalfix(t1);
}

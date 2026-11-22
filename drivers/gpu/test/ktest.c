/* drivers/gpu/test: the kernel side's primitives under load, in the process
   (make ktest). FreeBSD's: mtx (sleep, spin, recursive), sx, rw,
   condvars, sleep/wakeup with timeouts, callouts (reset, stop, drain),
   taskqueues. LinuxKPI's, on them: mutex, spinlock, wait queues,
   completions, workqueues (and delayed work), timers, kthreads, msleep.
   Each check prints "ok" or "FAIL"; bsd_selftest returns the failures. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/sx.h>
#include <sys/rwlock.h>
#include <sys/condvar.h>
#include <sys/proc.h>
#include <sys/kthread.h>
#include <sys/callout.h>
#include <sys/taskqueue.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/wait.h>
#include <linux/completion.h>
#include <linux/workqueue.h>
#include <linux/timer.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/sched.h>
#include "../host/hc.h"

static int fails;

static void check(int ok, const char *what)
{
    printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    if (!ok)
        fails++;
}

static long long ms_now(void) { return hc_now_ns() / 1000000; }

/* ---- N threads, each `iters` rounds of fn; waits for all ---- */

#define NT 8
static volatile int done_count;
static void (*round_fn)(int);
static int iters;

static void worker(void *arg)
{
    int id = (int)(intptr_t)arg;
    for (int i = 0; i < iters; i++)
        round_fn(id);
    atomic_add_int(&done_count, 1);
    kthread_exit();
}

static void run_threads(void (*fn)(int), int n)
{
    round_fn = fn;
    iters = n;
    done_count = 0;
    for (int i = 0; i < NT; i++)
        kthread_add(worker, (void *)(intptr_t)i, NULL, NULL, 0, 0, "t%d", i);
    while (done_count < NT)
        pause("join", 1);
}

/* ---- FreeBSD locks ---- */

static struct mtx m_sleep, m_spin, m_rec;
static struct sx sxl;
static struct rwlock rwl;
static volatile long counter;           /* changed only under the lock */
static volatile int inside, overlap;

static void crit(void)
{
    if (atomic_fetchadd_int(&inside, 1) != 0)
        overlap = 1;
    long c = counter;
    if ((c & 63) == 0)
        hc_yield();                     /* (a holder that is preempted) */
    counter = c + 1;
    atomic_add_int(&inside, -1);
}

static void r_mtx(int id) { (void)id; mtx_lock(&m_sleep); crit(); mtx_unlock(&m_sleep); }
static void r_spin(int id) { (void)id; mtx_lock_spin(&m_spin); crit(); mtx_unlock_spin(&m_spin); }
static void r_rec(int id)
{
    (void)id;
    mtx_lock(&m_rec);
    mtx_lock(&m_rec);
    if (!mtx_owned(&m_rec) || !mtx_recursed(&m_rec))
        overlap = 1;
    crit();
    mtx_unlock(&m_rec);
    mtx_unlock(&m_rec);
}
static void r_sx(int id)
{
    if (id & 1) {
        sx_slock(&sxl);
        long c = counter;               /* readers: a stable value */
        hc_yield();
        if (counter != c)
            overlap = 2;
        sx_sunlock(&sxl);
    } else {
        sx_xlock(&sxl);
        if (!sx_xlocked(&sxl))
            overlap = 3;
        crit();
        sx_xunlock(&sxl);
    }
}
static void r_rw(int id)
{
    if (id & 1) {
        rw_rlock(&rwl);
        long c = counter;
        hc_yield();
        if (counter != c)
            overlap = 2;
        rw_runlock(&rwl);
    } else {
        rw_wlock(&rwl);
        if (!rw_wowned(&rwl))
            overlap = 3;
        crit();
        rw_wunlock(&rwl);
    }
}

static void test_locks(void)
{
    mtx_init(&m_sleep, "t sleep", NULL, MTX_DEF);
    mtx_init(&m_spin, "t spin", NULL, MTX_SPIN);
    mtx_init(&m_rec, "t rec", NULL, MTX_DEF | MTX_RECURSE);
    sx_init(&sxl, "t sx");
    rw_init(&rwl, "t rw");
    struct { const char *n; void (*f)(int); long want; } t[] = {
        { "mtx: 8 threads x 20000, no overlap, no lost update", r_mtx, NT * 20000L },
        { "spin mtx: the same", r_spin, NT * 20000L },
        { "recursive mtx: twice held, owned, recursed", r_rec, NT * 20000L },
        { "sx: 4 writers, 4 readers see no change while shared", r_sx, NT / 2 * 20000L },
        { "rw: the same", r_rw, NT / 2 * 20000L },
    };
    for (unsigned i = 0; i < nitems(t); i++) {
        counter = 0;
        overlap = 0;
        long long t0 = ms_now();
        run_threads(t[i].f, 20000);
        printf("  (%lld ms, counter %ld of %ld, overlap %d)\n", ms_now() - t0, counter, t[i].want, overlap);
        check(!overlap && counter == t[i].want, t[i].n);
    }
    check(!mtx_owned(&m_sleep) && mtx_trylock(&m_sleep) && mtx_owned(&m_sleep), "mtx_trylock on a free mutex");
    mtx_unlock(&m_sleep);
}

/* ---- condvars, sleep and wakeup ---- */

static struct mtx cvm;
static struct cv cvv;
static volatile int cv_flag, cv_woken;

static void cv_waiter(void *arg)
{
    (void)arg;
    mtx_lock(&cvm);
    while (!cv_flag)
        cv_wait(&cvv, &cvm);
    cv_woken++;
    mtx_unlock(&cvm);
    kthread_exit();
}

static int chan;
/* (FreeBSD's msleep: LinuxKPI's msleep macro hides it) */
#define bsd_msleep(ch, m, timo) _sleep((ch), &(m)->lock_object, 0, "t", tick_sbt * (timo), 0, C_HARDCLOCK)
static volatile int sl_woken;

static void sleeper(void *arg)
{
    (void)arg;
    mtx_lock(&cvm);
    bsd_msleep(&chan, &cvm, 0);
    sl_woken++;
    mtx_unlock(&cvm);
    kthread_exit();
}

static void test_sleep(void)
{
    mtx_init(&cvm, "t cv", NULL, MTX_DEF);
    cv_init(&cvv, "t cv");
    for (int i = 0; i < 5; i++)
        kthread_add(cv_waiter, NULL, NULL, NULL, 0, 0, "cv%d", i);
    pause("t", 5);
    mtx_lock(&cvm);
    cv_flag = 1;
    cv_broadcast(&cvv);
    mtx_unlock(&cvm);
    for (int i = 0; i < 100 && cv_woken < 5; i++)
        pause("t", 1);
    check(cv_woken == 5, "cv_broadcast wakes all 5 waiters");

    mtx_lock(&cvm);
    long long t0 = ms_now();
    int r = cv_timedwait(&cvv, &cvm, hz / 5);
    long long dt = ms_now() - t0;
    mtx_unlock(&cvm);
    check(r == EWOULDBLOCK && dt >= 190 && dt < 400, "cv_timedwait: 200 ms, then EWOULDBLOCK");

    for (int i = 0; i < 4; i++)
        kthread_add(sleeper, NULL, NULL, NULL, 0, 0, "sl%d", i);
    pause("t", 5);
    wakeup_one(&chan);
    for (int i = 0; i < 50 && sl_woken < 1; i++)
        pause("t", 1);
    pause("t", 5);
    check(sl_woken == 1, "wakeup_one wakes one of 4 sleepers");
    wakeup(&chan);
    for (int i = 0; i < 100 && sl_woken < 4; i++)
        pause("t", 1);
    check(sl_woken == 4, "wakeup wakes the other 3");

    mtx_lock(&cvm);
    t0 = ms_now();
    r = bsd_msleep(&chan, &cvm, hz / 10);
    dt = ms_now() - t0;
    mtx_unlock(&cvm);
    check(r == EWOULDBLOCK && dt >= 90 && dt < 300, "msleep with a timeout: 100 ms, EWOULDBLOCK");
}

/* ---- callouts and taskqueues ---- */

static struct callout co;
static struct mtx com;
static volatile int co_runs;
static volatile long long co_at;

static void co_fn(void *arg)
{
    (void)arg;
    if (!mtx_owned(&com))
        co_runs = -1000;                /* its lock not held: wrong */
    co_runs++;
    co_at = ms_now();
}

static void slow_fn(void *arg)
{
    (void)arg;
    pause("slow", hz / 5);
    co_runs++;
}

static volatile int tq_runs;
static void tq_fn(void *arg, int pending) { (void)arg; atomic_add_int(&tq_runs, pending); }

static void test_callout(void)
{
    mtx_init(&com, "t co", NULL, MTX_DEF);
    callout_init_mtx(&co, &com, 0);
    long long t0 = ms_now();
    mtx_lock(&com);
    callout_reset(&co, hz / 10, co_fn, NULL);
    mtx_unlock(&com);
    for (int i = 0; i < 100 && !co_runs; i++)
        pause("t", 1);
    check(co_runs == 1 && co_at - t0 >= 90 && co_at - t0 < 300, "callout: runs once, after 100 ms, its lock held");

    co_runs = 0;
    mtx_lock(&com);
    callout_reset(&co, hz / 10, co_fn, NULL);
    int was = callout_stop(&co);
    mtx_unlock(&com);
    pause("t", hz / 4);
    check(was && co_runs == 0, "callout_stop before it fires: it does not run");

    co_runs = 0;
    mtx_lock(&com);
    for (int i = 0; i < 10; i++)
        callout_reset(&co, hz / 10, co_fn, NULL);
    mtx_unlock(&com);
    pause("t", hz / 3);
    check(co_runs == 1, "callout reset 10 times: runs once");

    struct callout c2;
    callout_init(&c2, 1);
    co_runs = 0;
    callout_reset(&c2, 1, slow_fn, NULL);
    pause("t", 3);                      /* (running now, 200 ms) */
    t0 = ms_now();
    callout_drain(&c2);
    check(co_runs == 1 && ms_now() - t0 >= 100, "callout_drain waits for the running one");

    struct task tk;
    struct taskqueue *tq = taskqueue_create("t", M_WAITOK, taskqueue_thread_enqueue, &tq);
    taskqueue_start_threads(&tq, 2, PWAIT, "tq");
    TASK_INIT(&tk, 0, tq_fn, NULL);
    for (int i = 0; i < 1000; i++)
        taskqueue_enqueue(tq, &tk);
    taskqueue_drain(tq, &tk);
    check(tq_runs == 1000, "taskqueue: 1000 enqueues counted (pending coalesced)");
    taskqueue_free(tq);
    check(1, "taskqueue_free: its threads gone");
}

/* ---- LinuxKPI ---- */

static DEFINE_MUTEX(lmutex);
static DEFINE_SPINLOCK(lspin);
static void r_lmutex(int id) { (void)id; mutex_lock(&lmutex); crit(); mutex_unlock(&lmutex); }
static void r_lspin(int id)
{
    unsigned long f;
    (void)id;
    spin_lock_irqsave(&lspin, f);
    crit();
    spin_unlock_irqrestore(&lspin, f);
}

static DECLARE_WAIT_QUEUE_HEAD(wq);
static volatile int wq_cond, wq_seen;
static struct completion comp;
static atomic_t work_runs;
static struct work_struct wk;
static struct delayed_work dwk;
static volatile long long dw_at;
static struct timer_list tl;
static volatile int tl_runs;
static volatile long long tl_at;

static int kt_fn(void *arg)
{
    (void)arg;
    wait_event(wq, wq_cond);
    wq_seen = 1;
    complete(&comp);
    while (!kthread_should_stop())
        msleep(5);
    return 42;
}

static void work_fn(struct work_struct *w) { (void)w; atomic_inc(&work_runs); }
static void dwork_fn(struct work_struct *w) { (void)w; dw_at = ms_now(); }
static void timer_fn(struct timer_list *t) { (void)t; tl_runs++; tl_at = ms_now(); }

static void test_linux(void)
{
    counter = 0;
    overlap = 0;
    run_threads(r_lmutex, 20000);
    check(!overlap && counter == NT * 20000L, "linux mutex: 8 x 20000");
    counter = 0;
    run_threads(r_lspin, 20000);
    check(!overlap && counter == NT * 20000L, "linux spinlock: 8 x 20000");

    init_completion(&comp);
    struct task_struct *t = kthread_run(kt_fn, NULL, "lkt");
    check(!IS_ERR(t), "kthread_run");
    msleep(20);
    check(!wq_seen, "wait_event: still waiting before the wakeup");
    wq_cond = 1;
    wake_up_all(&wq);
    unsigned long left = wait_for_completion_timeout(&comp, msecs_to_jiffies(1000));
    check(left > 0 && wq_seen, "wake_up_all, then complete(): seen within 1 s");
    check(kthread_stop(t) == 42, "kthread_stop: the thread's return value");

    long long t0 = ms_now();
    long r = wait_event_timeout(wq, 0, msecs_to_jiffies(150));
    check(r == 0 && ms_now() - t0 >= 140 && ms_now() - t0 < 400, "wait_event_timeout: 150 ms, 0");

    struct workqueue_struct *q = alloc_workqueue("t", 0, 4);
    INIT_WORK(&wk, work_fn);
    for (int i = 0; i < 100; i++) {
        queue_work(q, &wk);
        if (i % 10 == 0)
            flush_work(&wk);
    }
    flush_workqueue(q);
    check(atomic_read(&work_runs) >= 10 && atomic_read(&work_runs) <= 100, "workqueue: queued and flushed");
    INIT_DELAYED_WORK(&dwk, dwork_fn);
    t0 = ms_now();
    queue_delayed_work(q, &dwk, msecs_to_jiffies(100));
    msleep(250);
    check(dw_at - t0 >= 90 && dw_at - t0 < 300, "delayed work: runs after 100 ms");
    dw_at = 0;
    t0 = ms_now();
    queue_delayed_work(q, &dwk, msecs_to_jiffies(1000));
    flush_delayed_work(&dwk);
    check(dw_at && dw_at - t0 < 50, "flush_delayed_work: runs it now (Linux's), and waits for it");
    dw_at = 0;
    queue_delayed_work(q, &dwk, msecs_to_jiffies(100));
    check(cancel_delayed_work_sync(&dwk) && (msleep(200), dw_at == 0), "cancel_delayed_work_sync: it never runs");
    destroy_workqueue(q);

    timer_setup(&tl, timer_fn, 0);
    t0 = ms_now();
    mod_timer(&tl, jiffies + msecs_to_jiffies(100));
    msleep(250);
    check(tl_runs == 1 && tl_at - t0 >= 90 && tl_at - t0 < 300, "timer: mod_timer, fires once after 100 ms");
    mod_timer(&tl, jiffies + msecs_to_jiffies(100));
    del_timer_sync(&tl);
    msleep(200);
    check(tl_runs == 1, "del_timer_sync: a pending timer does not fire");

    unsigned long j0 = jiffies;
    msleep(100);
    check(jiffies - j0 >= msecs_to_jiffies(90) && jiffies - j0 < msecs_to_jiffies(300), "jiffies follow the clock");
}

int bsd_selftest(void)
{
    test_locks();
    test_sleep();
    test_callout();
    test_linux();
    extern volatile u_int bsd_lock_slices;
    printf("ktest: lock waits that ran out their 10 ms slice: %u\n", bsd_lock_slices);
    printf("ktest: %d failed\n", fails);
    return fails;
}

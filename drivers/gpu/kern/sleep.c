/* drivers/gpu/kern: FreeBSD's sleep queues, sleep and wakeup (LinuxKPI's
   wait queues, completions and schedule() are built on them). A wait
   channel hashes to one of 128 chains, each a lock and a list of the
   threads sleeping on its channels; a sleeper waits on its own word
   (bsd_tdx: wake), which a wakeup bumps. Timeouts are the host's (the
   futex wait's limit). No signals reach these threads: the _sig variants
   are the plain ones. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/sleepqueue.h>
#include <sys/time.h>
#include <machine/atomic.h>
#include "../host/hc.h"
#include "kern.h"

#define NCHAIN 128

struct chain {
    struct mtx lock;                    /* (zeroed: a usable unowned mutex) */
    struct thread *first;
};
static struct chain chains[NCHAIN];

static struct chain *chain(const void *wchan)
{
    uintptr_t h = (uintptr_t)wchan;
    return &chains[((h >> 8) ^ (h >> 3)) % NCHAIN];
}

void sleepq_lock(const void *wchan) { mtx_lock_spin(&chain(wchan)->lock); }
void sleepq_release(const void *wchan) { mtx_unlock_spin(&chain(wchan)->lock); }

/* the chain locked (sleepq_lock) */
void sleepq_add(const void *wchan, struct lock_object *lock, const char *wmesg, int flags, int queue)
{
    struct chain *c = chain(wchan);
    struct thread *td = curthread;
    struct bsd_tdx *x = bsd_tdx(td);
    (void)lock; (void)flags;
    td->td_wmesg = wmesg;
    x->wchan = (void *)(uintptr_t)wchan;
    x->queue = queue;
    x->timedout = 0;
    x->deadline = 0;
    x->qnext = c->first;
    c->first = td;
}

void sleepq_set_timeout_sbt(const void *wchan, sbintime_t sbt, sbintime_t pr, int flags)
{
    (void)wchan; (void)pr;
    long long ns = sbttons(sbt);
    if (flags & C_ABSOLUTE)
        ns -= sbttons(sbinuptime());
    bsd_tdx(curthread)->deadline = hc_now_ns() + (ns > 0 ? ns : 0);
}

static void unlink(struct chain *c, struct thread *td)
{
    for (struct thread **pp = &c->first; *pp; pp = &bsd_tdx(*pp)->qnext)
        if (*pp == td) {
            *pp = bsd_tdx(td)->qnext;
            return;
        }
}

static void wake(struct chain *c, struct thread *td)
{
    struct bsd_tdx *x = bsd_tdx(td);
    unlink(c, td);
    x->wchan = NULL;
    atomic_add_int(&x->wake, 1);
    hc_wake(&x->wake, 1);
}

/* the chain locked; returned unlocked. 0, or EWOULDBLOCK (timed out) */
static int sleep_here(const void *wchan)
{
    struct chain *c = chain(wchan);
    struct thread *td = curthread;
    struct bsd_tdx *x = bsd_tdx(td);
    for (;;) {
        if (!x->wchan) {
            mtx_unlock_spin(&c->lock);
            return 0;
        }
        long long left = -1;
        if (x->deadline) {
            left = x->deadline - hc_now_ns();
            if (left <= 0) {
                unlink(c, td);
                x->wchan = NULL;
                mtx_unlock_spin(&c->lock);
                return EWOULDBLOCK;
            }
        }
        int seq = x->wake;
        mtx_unlock_spin(&c->lock);
        hc_wait(&x->wake, seq, left);
        mtx_lock_spin(&c->lock);
    }
}

void sleepq_wait(const void *wchan, int pri) { (void)pri; sleep_here(wchan); }
int sleepq_wait_sig(const void *wchan, int pri) { (void)pri; sleep_here(wchan); return 0; }
int sleepq_timedwait(const void *wchan, int pri) { (void)pri; return sleep_here(wchan); }
int sleepq_timedwait_sig(const void *wchan, int pri) { (void)pri; return sleep_here(wchan); }

/* the chain locked: the first sleeper on wchan (in queue) woken */
void sleepq_signal(const void *wchan, int flags, int pri, int queue)
{
    struct chain *c = chain(wchan);
    (void)flags; (void)pri;
    struct thread *last = NULL;
    for (struct thread *td = c->first; td; td = bsd_tdx(td)->qnext)
        if (bsd_tdx(td)->wchan == wchan && bsd_tdx(td)->queue == queue)
            last = td;                  /* (the list is newest first: the oldest is woken) */
    if (last)
        wake(c, last);
}

void sleepq_broadcast(const void *wchan, int flags, int pri, int queue)
{
    struct chain *c = chain(wchan);
    (void)flags; (void)pri;
    for (struct thread *td = c->first, *n; td; td = n) {
        n = bsd_tdx(td)->qnext;
        if (bsd_tdx(td)->wchan == wchan && bsd_tdx(td)->queue == queue)
            wake(c, td);
    }
}

void sleepq_remove(struct thread *td, const void *wchan)
{
    struct chain *c = chain(wchan);
    mtx_lock_spin(&c->lock);
    if (bsd_tdx(td)->wchan == wchan)
        wake(c, td);
    mtx_unlock_spin(&c->lock);
}

u_int sleepq_sleepcnt(const void *wchan, int queue)
{
    u_int n = 0;
    for (struct thread *td = chain(wchan)->first; td; td = bsd_tdx(td)->qnext)
        n += bsd_tdx(td)->wchan == wchan && bsd_tdx(td)->queue == queue;
    return n;
}

int sleepq_type(const void *wchan) { (void)wchan; return 0; }

/* ---- sleep and wakeup ---- */

int _sleep(const void *ident, struct lock_object *lock, int priority, const char *wmesg, sbintime_t sbt,
           sbintime_t pr, int flags)
{
    struct lock_class *class = lock ? LOCK_CLASS(lock) : NULL;
    uintptr_t how = 0;
    sleepq_lock(ident);
    sleepq_add(ident, lock, wmesg, 0, 0);
    if (sbt)
        sleepq_set_timeout_sbt(ident, sbt, pr, flags);
    if (lock)
        how = class->lc_unlock(lock);
    int r = sleep_here(ident);
    if (lock && !(priority & PDROP))
        class->lc_lock(lock, how);
    return r;
}

int msleep_spin_sbt(const void *ident, struct mtx *mtx, const char *wmesg, sbintime_t sbt, sbintime_t pr, int flags)
{
    return _sleep(ident, &mtx->lock_object, 0, wmesg, sbt, pr, flags);
}

int pause_sbt(const char *wmesg, sbintime_t sbt, sbintime_t pr, int flags)
{
    static int never;
    (void)wmesg; (void)pr; (void)flags;
    long long ns = sbttons(sbt);
    long long end = hc_now_ns() + (ns > 0 ? ns : 1);
    for (long long left; (left = end - hc_now_ns()) > 0;)
        hc_wait(&never, 0, left);
    return EWOULDBLOCK;
}

void wakeup(const void *ident)
{
    sleepq_lock(ident);
    sleepq_broadcast(ident, 0, 0, 0);
    sleepq_release(ident);
}

void wakeup_one(const void *ident)
{
    sleepq_lock(ident);
    sleepq_signal(ident, 0, 0, 0);
    sleepq_release(ident);
}

void wakeup_any(const void *ident) { wakeup_one(ident); }

/* Rainyday: futexes. A waiter sleeps on a key: (mm, address) for a private
   futex or one in private memory, and the physical address for one in a
   shared mapping, so processes sharing the page meet (as Linux's keys do,
   by mm or by page). A waiter may wait on several (futex_waitv); a wake
   says which one it was.

   futex(2): WAIT, WAKE, the BITSET pair, REQUEUE, CMP_REQUEUE, WAKE_OP,
   and the priority-inheritance locks LOCK_PI, LOCK_PI2, TRYLOCK_PI and
   UNLOCK_PI (ownership is handed over as Linux does; priorities are not
   boosted). futex_waitv, and the futex2 calls futex_wake, futex_wait and
   futex_requeue, for 32-bit futexes.
   Not here: WAIT_REQUEUE_PI and CMP_REQUEUE_PI (glibc's condition
   variables no longer use them). */
#include "spin.h"
#include <stdint.h>
#include "proc.h"
#include "ns.h"
#include "errno.h"
#include "kmalloc.h"
#include "lib/string.h"
#include "mm.h"
#include "uaccess.h"
#include "uabi.h"
#include "asm/clock.h"
#include "asm/smp.h"
#include "asm/layout.h"
#include "asm/atomic.h"

#define FUTEX_WAIT            0
#define FUTEX_WAKE            1
#define FUTEX_REQUEUE         3
#define FUTEX_CMP_REQUEUE     4
#define FUTEX_WAKE_OP         5
#define FUTEX_LOCK_PI         6
#define FUTEX_UNLOCK_PI       7
#define FUTEX_TRYLOCK_PI      8
#define FUTEX_WAIT_BITSET     9
#define FUTEX_WAKE_BITSET     10
#define FUTEX_LOCK_PI2        13
#define FUTEX_PRIVATE_FLAG    128
#define FUTEX_CLOCK_REALTIME  256

#define FUTEX_WAITERS     0x80000000u
#define FUTEX_OWNER_DIED  0x40000000u
#define FUTEX_TID_MASK    0x3FFFFFFFu

#define FUTEX2_SIZE_U32   0x02
#define FUTEX2_SIZE_MASK  0x03
#define FUTEX2_PRIVATE    128
#define FUTEX_WAITV_MAX   128

#define ALL 0xFFFFFFFFu

/* ---- keys ---- */

/* the key of uaddr in p: 0, or -EFAULT / -EINVAL */
static int key_of(struct proc *p, uint64_t uaddr, int private, struct futex_q *k)
{
    if ((uaddr & 3))
        return -EINVAL;
    if (!uvm_range_ok(p, uaddr, 4))
        return -EFAULT;
    k->mm = p->mm;
    k->addr = uaddr;
    if (private)
        return 0;
    struct vma *v = uvm_find(p, uaddr);
    if (!v || !v->shared)
        return 0;
    uint64_t page = uaddr & ~0xFFFUL;
    uint64_t pa = uvm_lookup(p, page);
    if (!pa) {
        if (uvm_fault_wait(p, uaddr, 0) < 0)
            return -EFAULT;
        pa = uvm_lookup(p, page);
    }
    k->mm = 0;                          /* shared: the page itself */
    k->addr = pa + (uaddr & 0xFFF);
    return 0;
}

static int same(const struct futex_q *a, const struct futex_q *b)
{
    return a->mm == b->mm && a->addr == b->addr;
}

/* the futex word, read once, in one load */
static int get(unsigned long uaddr, uint32_t *v)
{
    return get_user_u32(v, uaddr) ? -EFAULT : 0;
}


/* ---- waiting and waking ---- */

/* The waiters, in lists by a hash of their key (one key: futex_wait,
   the PI lock), in the order they came, and one list for those waiting
   on several (futex_waitv), which every wake looks at too: a wake looks
   at its key's waiters, not at the table (0043). Under the kernel lock. */
#define FW_HASH 256
static struct proc *fw_head[FW_HASH + 1], *fw_tail[FW_HASH + 1];
/* (CONFIG_BIGLOCK=n) the lists' links and the keys of those on them: a
   private FUTEX_WAKE runs without the big lock (futex_wake_nolock), so
   whatever changes them takes this; a waiter's futex_woken is set and
   read under sched_lock (spin.h) */
static struct spin fw_lock;
extern struct spin sched_lock;

static int fw_index(const struct futex_q *k)
{
    uintptr_t x = (uintptr_t)k->mm ^ (uintptr_t)(k->addr >> 2) ^ (uintptr_t)(k->addr >> 12);
    return (int)((x ^ (x >> 8) ^ (x >> 16)) % FW_HASH);
}

static void fw_link_locked(struct proc *p)
{
    int i = p->nfq == 1 ? fw_index(&p->fq[0]) : FW_HASH;
    p->fw_next = 0;
    p->fw_prev = fw_tail[i];
    if (fw_tail[i])
        fw_tail[i]->fw_next = p;
    else
        fw_head[i] = p;
    fw_tail[i] = p;
    p->fw_list = i + 1;
}

static void fw_unlink_locked(struct proc *p)
{
    if (!p->fw_list)
        return;
    int i = p->fw_list - 1;
    if (p->fw_prev)
        p->fw_prev->fw_next = p->fw_next;
    else
        fw_head[i] = p->fw_next;
    if (p->fw_next)
        p->fw_next->fw_prev = p->fw_prev;
    else
        fw_tail[i] = p->fw_prev;
    p->fw_next = p->fw_prev = 0;
    p->fw_list = 0;
}

static void fw_unlink(struct proc *p)
{
    spin_lock(&fw_lock);
    fw_unlink_locked(p);
    spin_unlock(&fw_lock);
}

void futex_forget(struct proc *p)       /* (proc_free: never on a list by then, but sure) */
{
    fw_unlink(p);
}

/* the waiters that may wait on k: its list, then the several-key ones */
#define FOR_WAITERS(q, k, nx) \
    for (int fw_l_ = 0, fw_i_ = fw_index(k); fw_l_ < 2; fw_l_++, fw_i_ = FW_HASH) \
        for (struct proc *q = fw_head[fw_i_], *nx; q && ((nx = q->fw_next), 1); q = nx)

/* A waiter is on its list before it looks at the word for the last time
   (wait_enter, then the look, then wait_sleep): a wake that comes between,
   without the big lock, finds it there and sets futex_woken, and the sleep
   does not happen. A waiter that looks and leaves (wait_leave) returns 0
   rather than -EAGAIN if a wake took it meanwhile: else that wake would be
   lost to the others waiting. */
static void wait_enter(struct futex_q *qs, int n)
{
    struct proc *p = current;
    p->fq = qs;
    p->futex_woken = 0;
    spin_lock(&fw_lock);
    p->nfq = n;
    fw_link_locked(p);
    spin_unlock(&fw_lock);
}

static int wait_leave(void)
{
    struct proc *p = current;
    spin_lock(&fw_lock);
    fw_unlink_locked(p);
    p->nfq = 0;
    spin_unlock(&fw_lock);
    p->fq = 0;
    return p->futex_woken;              /* (stable: off the list, no wake sets it) */
}

/* CONFIG_BIGLOCK=n (0192): a moment awake before the sleep, on the list
   already, the big lock let go if held (a shared futex's wait has it: its
   key is the address space's): a wake meanwhile only sets the flag, and
   the call returns without a sleep and two switches (a ping-pong, a lock
   handed straight back). With the big lock a waiter spun for the lock
   instead, which did the same by chance. As Linux's adaptive spinning */
#define FUTEX_SPIN_NS 10000
static int wait_spin(void)
{
    struct proc *p = current;
    if (!FINE_LOCKS || ncpu < 2)
        return 0;
    int held = bkl_mine();
    if (held)
        bkl_unlock();
    for (uint64_t until = clock_ns() + FUTEX_SPIN_NS;
         !__atomic_load_n(&p->futex_woken, __ATOMIC_ACQUIRE) && !signal_pending(p) && clock_ns() < until; )
        cpu_relax();
    if (held)
        bkl_lock();
    return __atomic_load_n(&p->futex_woken, __ATOMIC_ACQUIRE) != 0;
}

/* sleep on what wait_enter linked until a wake (its index), a signal or the tick */
static long wait_sleep(uint64_t tick)
{
    struct proc *p = current;
    if (wait_spin())
        return wait_leave() - 1;        /* (woken while awake: its index) */
    int r = sleep_until_flag(&p->futex_woken, tick, &p->futex_woken);
    int w = wait_leave();
    if (w)
        return w - 1;
    return r < 0 ? -EINTR : -ETIMEDOUT;
}

static long wait_on(struct futex_q *qs, int n, uint64_t tick)
{
    wait_enter(qs, n);
    return wait_sleep(tick);
}

/* q, on a list (fw_lock held), taken by a wake on its key j: once only;
   runnable if it sleeps on its futex already, else it sees the flag */
static int take_waiter(struct proc *q, int j)
{
    int took = 0;
    spin_lock(&sched_lock);
    if (!q->futex_woken) {
        q->futex_woken = j + 1;
        if (q->state == P_SLEEPING && q->chan == &q->futex_woken)
            proc_runnable_locked(q);
        took = 1;
    }
    spin_unlock(&sched_lock);
    return took;
}

/* the waiters on k, up to n of them; with take, the first one only is
   returned (not woken) in *first */
static long wake_key(const struct futex_q *k, int n, uint32_t bitset)
{
    int woken = 0;
    spin_lock(&fw_lock);
    FOR_WAITERS(q, k, nx) {
        if (woken >= n)
            break;
        if (!q->nfq || q->futex_woken)
            continue;
        for (int j = 0; j < q->nfq; j++)
            if (same(&q->fq[j], k) && (q->fq[j].bitset & bitset)) {
                woken += take_waiter(q, j);
                break;
            }
    }
    spin_unlock(&fw_lock);
    return woken;
}

/* FUTEX_WAKE and FUTEX_WAKE_BITSET with FUTEX_PRIVATE_FLAG, without the big
   lock (syscall.c's nolock path, CONFIG_BIGLOCK=n): a private key is the
   caller's memory map and the address, nothing to look up. An address the
   process has not mapped wakes nobody (0, as Linux; under the lock it is
   -EFAULT). -ENOSYS: not this call, take the usual way. */
long futex_wake_nolock(uint64_t uaddr, int op, uint32_t val, uint32_t val3)
{
    int cmd = op & ~FUTEX_PRIVATE_FLAG;
    if (!(op & FUTEX_PRIVATE_FLAG) || (cmd != FUTEX_WAKE && cmd != FUTEX_WAKE_BITSET))
        return -ENOSYS;
    uint32_t bits = cmd == FUTEX_WAKE ? ALL : val3;
    if (!bits || (uaddr & 3))
        return -EINVAL;
    if (uaddr >= USER_TOP)
        return -EFAULT;
    struct futex_q k = { .mm = current->mm, .addr = uaddr };
    return wake_key(&k, (int)val, bits);
}

/* CONFIG_BIGLOCK=n (0192 step 3): a private FUTEX_WAIT or WAIT_BITSET with
   no timeout, without the big lock: the key is the process's own memory,
   the lists are fw_lock's, the sleep sched_lock's (a word whose page is
   not there faults into the trap handler, which takes the lock itself) */
long futex_wait_nolock(uint64_t uaddr, int op, uint32_t val, uint32_t val3)
{
    int cmd = op & ~FUTEX_PRIVATE_FLAG;
    if (!(op & FUTEX_PRIVATE_FLAG) || (cmd != FUTEX_WAIT && cmd != FUTEX_WAIT_BITSET))
        return -ENOSYS;
    uint32_t bits = cmd == FUTEX_WAIT ? ALL : val3;
    if (!bits || (uaddr & 3))
        return -EINVAL;
    if (uaddr >= USER_TOP)
        return -EFAULT;
    struct proc *p = current;
    struct futex_q *k = &p->fq1;
    k->mm = p->mm;
    k->addr = uaddr;
    k->bitset = bits;
    wait_enter(k, 1);
    uint32_t v;
    long r = get(uaddr, &v) < 0 ? -EFAULT : v != val ? -EAGAIN : 0;
    if (r < 0)
        return wait_leave() ? 0 : r;
    long w = wait_sleep(0);
    return w >= 0 ? 0 : w;
}

static struct proc *first_waiter(const struct futex_q *k, struct proc *skip)
{
    struct proc *f = 0;
    spin_lock(&fw_lock);
    FOR_WAITERS(q, k, nx) {
        if (f)
            break;
        if (q == skip || !q->nfq || q->futex_woken)    /* (asleep or not yet: do_requeue) */
            continue;
        for (int j = 0; j < q->nfq; j++)
            if (same(&q->fq[j], k)) {
                f = q;
                break;
            }
    }
    spin_unlock(&fw_lock);
    return f;
}

/* the kernel's own wakes (thread exit, robust lists): as FUTEX_WAKE does */
long futex_wake(struct proc *p, uint64_t uaddr, int n)
{
    struct futex_q k;
    if (key_of(p, uaddr, 0, &k) < 0)
        return 0;
    return wake_key(&k, n, ALL);
}

static long do_wait(uint64_t uaddr, uint32_t val, uint64_t tick, uint32_t bitset, int private)
{
    struct proc *p = current;
    if (!bitset)
        return -EINVAL;
    struct futex_q *k = &p->fq1;
    int r = key_of(p, uaddr, private, k);
    if (r < 0)
        return r;
    k->bitset = bitset;
    wait_enter(k, 1);
    uint32_t v;
    r = get(uaddr, &v) < 0 ? -EFAULT : v != val ? -EAGAIN : 0;
    if (r < 0)
        return wait_leave() ? 0 : r;
    long w = wait_sleep(tick);
    return w >= 0 ? 0 : w;
}

static long do_requeue(uint64_t uaddr, int n, uint64_t uaddr2, int n2, int private)
{
    if (n < 0 || n2 < 0)
        return -EINVAL;
    struct futex_q k1, k2;
    int r;
    if ((r = key_of(current, uaddr, private, &k1)) < 0 || (r = key_of(current, uaddr2, private, &k2)) < 0)
        return r;
    long woken = wake_key(&k1, n, ALL);
    int moved = 0, onto_itself = same(&k1, &k2);
    spin_lock(&fw_lock);
    /* (onto itself: counted, left where they are, as Linux; moved to the
       end of the list it walks, each would come round again for ever) */
    struct proc *last = 0;
    for (struct proc *q = fw_head[fw_index(&k1)]; q; q = q->fw_next)
        last = q;
    for (struct proc *q = fw_head[fw_index(&k1)], *nx, *end = last; q && moved < n2; q = q == end ? 0 : nx) {
        nx = q->fw_next;
        /* (a waiter on the list, asleep or not yet: CONFIG_BIGLOCK=n has
           waiters on it still running, a lock-free wait or one spinning
           before its sleep, 0192; left on the old key it would sleep there
           with nobody to wake it) */
        if (q->nfq != 1 || q->futex_woken || !same(&q->fq[0], &k1))
            continue;
        moved++;
        if (onto_itself)
            continue;
        fw_unlink_locked(q);            /* (to its new key's list, at the end) */
        q->fq[0].mm = k2.mm;
        q->fq[0].addr = k2.addr;
        fw_link_locked(q);
    }
    spin_unlock(&fw_lock);
    return woken + moved;
}

/* FUTEX_WAKE_OP: *uaddr2 = op(old, oparg); wake n on uaddr, and n2 on
   uaddr2 if cmp(old, cmparg) */
static long do_wake_op(uint64_t uaddr, int n, unsigned long uaddr2, int n2, uint32_t code, int private)
{
    struct futex_q k1, k2;
    int r;
    if ((r = key_of(current, uaddr, private, &k1)) < 0 || (r = key_of(current, uaddr2, private, &k2)) < 0)
        return r;
    int op = (int)((code >> 28) & 7), cmp = (int)((code >> 24) & 15);
    int32_t oparg = (int32_t)(code << 8) >> 20, cmparg = (int32_t)(code << 20) >> 20;
    if (code & (8u << 28))              /* FUTEX_OP_OPARG_SHIFT */
        oparg = oparg < 0 || oparg > 31 ? 0 : 1 << oparg;
    if (op > 4)
        return -ENOSYS;
    /* the word changes atomically: user space on another CPU may be
       changing it too */
    uint32_t old, nv, seen;
    if (get(uaddr2, &old) < 0)
        return -EFAULT;
    for (;; old = seen) {
        switch (op) {
        case 0: nv = (uint32_t)oparg; break;
        case 1: nv = old + (uint32_t)oparg; break;
        case 2: nv = old | (uint32_t)oparg; break;
        case 3: nv = old & ~(uint32_t)oparg; break;
        default: nv = old ^ (uint32_t)oparg; break;
        }
        if (cmpxchg_user_u32(uaddr2, old, nv, &seen))
            return -EFAULT;
        if (seen == old)
            break;
    }
    int32_t o = (int32_t)old;
    int hit;
    switch (cmp) {
    case 0: hit = o == cmparg; break;
    case 1: hit = o != cmparg; break;
    case 2: hit = o < cmparg; break;
    case 3: hit = o <= cmparg; break;
    case 4: hit = o > cmparg; break;
    case 5: hit = o >= cmparg; break;
    default: return -ENOSYS;
    }
    long woken = wake_key(&k1, n, ALL);
    if (hit)
        woken += wake_key(&k2, n2, ALL);
    return woken;
}

/* ---- priority inheritance (the ownership protocol) ---- */

/* the tid a thread's futex words hold: its own, as its pid namespace numbers it */
static uint32_t own_tid(struct proc *p)
{
    return (uint32_t)pid_nr_ns(p->pid, pidns_active(p));
}

static int alive(int tid)
{
    struct proc *q = proc_find_user(tid);
    return q && q->state != P_UNUSED && q->state != P_ZOMBIE && own_tid(q) == (uint32_t)tid;
}

static long lock_pi(unsigned long uaddr, uint64_t tick, int private, int try)
{
    struct proc *p = current;
    struct futex_q *k = &p->fq1;
    int r = key_of(p, uaddr, private, k);
    if (r < 0)
        return r;
    k->bitset = ALL;
    uint32_t tid = own_tid(p);
    for (;;) {
        uint32_t v;
        if (get(uaddr, &v) < 0)
            return -EFAULT;
        uint32_t owner = v & FUTEX_TID_MASK;
        if (owner == tid)
            return -EDEADLK;
        /* (each change is a compare and exchange: the owner may be
           unlocking in user space on another CPU; if the word moved, look
           again) */
        if (!owner) {                   /* free (or its owner died): ours */
            uint32_t nv = tid | (v & FUTEX_OWNER_DIED);
            if (first_waiter(k, p))
                nv |= FUTEX_WAITERS;
            uint32_t seen;
            if (cmpxchg_user_u32(uaddr, v, nv, &seen))
                return -EFAULT;
            if (seen != v)
                continue;
            return 0;
        }
        if (try)
            return -EAGAIN;
        if (!alive((int)owner))
            return -ESRCH;              /* an owner gone without its robust list saying so */
        if (!(v & FUTEX_WAITERS)) {
            uint32_t seen;
            if (cmpxchg_user_u32(uaddr, v, v | FUTEX_WAITERS, &seen))
                return -EFAULT;
            if (seen != v)
                continue;
        }
        long w = wait_on(k, 1, tick);
        if (get(uaddr, &v) == 0 && (v & FUTEX_TID_MASK) == tid)
            return 0;                   /* handed over by the unlock */
        if (w < 0)
            return w;
    }
}

static long unlock_pi(unsigned long uaddr, int private)
{
    struct proc *p = current;
    struct futex_q k;
    int r = key_of(p, uaddr, private, &k);
    if (r < 0)
        return r;
    uint32_t v;
    if (get(uaddr, &v) < 0)
        return -EFAULT;
    if ((v & FUTEX_TID_MASK) != own_tid(p))
        return -EPERM;
    struct proc *next = first_waiter(&k, 0);
    uint32_t nv = 0;
    if (next) {
        nv = own_tid(next);
        if (first_waiter(&k, next))
            nv |= FUTEX_WAITERS;
    }
    /* only the owner changes an owned word, but a locker in the kernel
       sets FUTEX_WAITERS under the same lock: a plain exchange is right */
    uint32_t seen;
    if (cmpxchg_user_u32(uaddr, v, nv, &seen))
        return -EFAULT;
    if (seen != v)
        return -EAGAIN;                 /* (it moved under us: user space was not following the protocol) */
    if (!next)
        return 0;
    spin_lock(&fw_lock);
    for (int j = 0; j < next->nfq; j++)
        if (same(&next->fq[j], &k)) {
            take_waiter(next, j);
            break;
        }
    spin_unlock(&fw_lock);
    return 0;
}

/* ---- the calls ---- */

/* an absolute time on a clock: its tick, or -ETIMEDOUT if it has passed */
static long abs_tick(int clock, const int64_t *ts, uint64_t *tick)
{
    if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000)
        return -EINVAL;
    int64_t s, ns;
    if (clock_read(clock, &s, &ns) < 0)
        return -EINVAL;
    s = ts[0] - s;
    ns = ts[1] - ns;
    if (ns < 0) {
        ns += 1000000000;
        s--;
    }
    if (s < 0)
        return -ETIMEDOUT;
    *tick = ticks_after(s, ns);
    return 0;
}

long sys_futex(uint64_t uaddr, int op, uint32_t val, unsigned long a3, uint64_t uaddr2, uint32_t val3)
{
    int cmd = op & ~(FUTEX_PRIVATE_FLAG | FUTEX_CLOCK_REALTIME);
    int private = (op & FUTEX_PRIVATE_FLAG) != 0;
    int realtime = (op & FUTEX_CLOCK_REALTIME) != 0;
    if (realtime && cmd != FUTEX_WAIT && cmd != FUTEX_WAIT_BITSET && cmd != FUTEX_LOCK_PI2)
        return -ENOSYS;
    uint64_t tick = 0;
    long r;
    switch (cmd) {
    case FUTEX_WAIT:
    case FUTEX_WAIT_BITSET:
    case FUTEX_LOCK_PI:
    case FUTEX_LOCK_PI2:
        if (a3) {
            int64_t ts[2];
            if (copy_from_user(ts, a3, sizeof ts))
                return -EFAULT;
            if (cmd == FUTEX_WAIT) {    /* relative */
                if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000)
                    return -EINVAL;
                tick = ticks_after(ts[0], ts[1]);
            } else {                    /* absolute: LOCK_PI on REALTIME, as Linux */
                int clock = cmd == FUTEX_LOCK_PI || realtime ? 0 : 1;
                if ((r = abs_tick(clock, ts, &tick)) < 0)
                    return r;
            }
            if (tick == 0)
                tick = 1;
        }
        break;
    }
    switch (cmd) {
    case FUTEX_WAIT:
        return do_wait(uaddr, val, tick, ALL, private);
    case FUTEX_WAIT_BITSET:
        return do_wait(uaddr, val, tick, val3, private);
    case FUTEX_WAKE:
    case FUTEX_WAKE_BITSET: {
        struct futex_q k;
        uint32_t bits = cmd == FUTEX_WAKE ? ALL : val3;
        if (!bits)
            return -EINVAL;
        if ((r = key_of(current, uaddr, private, &k)) < 0)
            return r;
        return wake_key(&k, (int)val, bits);
    }
    case FUTEX_CMP_REQUEUE: {
        uint32_t v;
        if ((int)val < 0 || (int)a3 < 0)
            return -EINVAL;             /* (counts, before the value: CVE-2018-6927) */
        if (get(uaddr, &v) < 0)
            return -EFAULT;
        if (v != val3)
            return -EAGAIN;
    }
        /* fall through */
    case FUTEX_REQUEUE:
        return do_requeue(uaddr, (int)val, uaddr2, (int)a3, private);
    case FUTEX_WAKE_OP:
        return do_wake_op(uaddr, (int)val, uaddr2, (int)a3, val3, private);
    case FUTEX_LOCK_PI:
    case FUTEX_LOCK_PI2:
        return lock_pi(uaddr, tick, private, 0);
    case FUTEX_TRYLOCK_PI:
        return lock_pi(uaddr, 0, private, 1);
    case FUTEX_UNLOCK_PI:
        return unlock_pi(uaddr, private);
    }
    return -ENOSYS;
}

/* ---- futex2 ---- */

struct futex_waitv_k {
    uint64_t val, uaddr;
    uint32_t flags, reserved;
};

static int flags2_ok(uint32_t flags)
{
    return (flags & ~(uint32_t)(FUTEX2_SIZE_MASK | FUTEX2_PRIVATE)) == 0 &&
           (flags & FUTEX2_SIZE_MASK) == FUTEX2_SIZE_U32;
}

/* an absolute timeout on clock (MONOTONIC or REALTIME) */
static long timeout2(unsigned long uts, int clock, uint64_t *tick)
{
    *tick = 0;
    if (!uts)
        return 0;
    if (clock != 0 && clock != 1)
        return -EINVAL;
    int64_t ts[2];
    if (copy_from_user(ts, uts, sizeof ts))
        return -EFAULT;
    if (UWORD == 4)                     /* (its nsec is a long; what follows it is padding) */
        ts[1] = (int32_t)ts[1];
    long r = abs_tick(clock, ts, tick);
    if (r == 0 && *tick == 0)
        *tick = 1;
    return r;
}

long sys_futex_waitv(unsigned long uw, unsigned n, unsigned flags, uint64_t uts, int clock)
{
    struct proc *p = current;
    if (flags || n == 0 || n > FUTEX_WAITV_MAX || !uw)   /* (NULL waiters: EINVAL, as Linux) */
        return -EINVAL;
    struct futex_waitv_k *w = kmalloc(n * sizeof *w);
    if (!w)
        return -ENOMEM;
    if (copy_from_user(w, uw, (uint64_t)n * sizeof *w)) {
        kfree(w);
        return -EFAULT;
    }
    uint64_t tick;
    long r = timeout2(uts, clock, &tick);
    struct futex_q *qs = r < 0 ? 0 : kmalloc(n * sizeof *qs);
    if (!qs) {
        kfree(w);
        return r < 0 ? r : -ENOMEM;
    }
    for (unsigned i = 0; i < n && r == 0; i++) {
        if (w[i].reserved || !flags2_ok(w[i].flags) || w[i].val > 0xFFFFFFFFu)
            r = -EINVAL;
        else if ((r = key_of(p, w[i].uaddr, (w[i].flags & FUTEX2_PRIVATE) != 0, &qs[i])) == 0)
            qs[i].bitset = ALL;
    }
    if (r == 0) {
        wait_enter(qs, (int)n);
        for (unsigned i = 0; i < n && r == 0; i++) {
            uint32_t v;
            if (get(w[i].uaddr, &v) < 0)
                r = -EFAULT;
            else if (v != (uint32_t)w[i].val)
                r = -EAGAIN;
        }
        if (r < 0) {
            int took = wait_leave();
            if (took)
                r = took - 1;           /* (a wake took it meanwhile: that one's index) */
        } else {
            r = wait_sleep(tick);
        }
    }
    kfree(qs);
    kfree(w);
    return r;
}

long sys_futex2_wake(uint64_t uaddr, uint64_t mask, int n, unsigned flags)
{
    if (!flags2_ok(flags) || !(uint32_t)mask || mask > 0xFFFFFFFFu)
        return -EINVAL;
    struct futex_q k;
    long r = key_of(current, uaddr, (flags & FUTEX2_PRIVATE) != 0, &k);
    if (r < 0)
        return r;
    return wake_key(&k, n, (uint32_t)mask);
}

long sys_futex2_wait(uint64_t uaddr, uint64_t val, uint64_t mask, unsigned flags, uint64_t uts,
                     int clock)
{
    if (!flags2_ok(flags) || !(uint32_t)mask || mask > 0xFFFFFFFFu || val > 0xFFFFFFFFu)
        return -EINVAL;
    uint64_t tick;
    long r = timeout2(uts, clock, &tick);
    if (r < 0)
        return r;
    return do_wait(uaddr, (uint32_t)val, tick, (uint32_t)mask, (flags & FUTEX2_PRIVATE) != 0);
}

long sys_futex2_requeue(unsigned long uw, unsigned flags, int n, int n2)
{
    struct futex_waitv_k w[2];
    if (flags)
        return -EINVAL;
    if (copy_from_user(w, uw, sizeof w))
        return -EFAULT;
    if (!flags2_ok(w[0].flags) || !flags2_ok(w[1].flags) || w[0].reserved || w[1].reserved ||
        (w[0].flags & FUTEX2_PRIVATE) != (w[1].flags & FUTEX2_PRIVATE) || n < 0 || n2 < 0)
        return -EINVAL;
    uint32_t v;
    if (get(w[0].uaddr, &v) < 0)
        return -EFAULT;
    if (v != (uint32_t)w[0].val)
        return -EAGAIN;
    return do_requeue(w[0].uaddr, n, w[1].uaddr, n2, (w[0].flags & FUTEX2_PRIVATE) != 0);
}

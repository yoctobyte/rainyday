/* drivers/gpu/kern: FreeBSD's locks (mtx, sx, rw, condvar), their words as
   FreeBSD encodes them (the owner's struct thread, or a count of sharers,
   and flags), so that the inline tests FreeBSD's headers make on them
   (mtx_owned, sx_xlocked, rw_wowned) hold. Waiting: the host's futex on
   the word's low 32 bits, never for more than 10 ms at a time (a wakeup
   lost to the 32-bit view costs that much, not a hang). Spin mutexes are
   the same as sleep ones: in a process, a holder that is preempted is
   just waited for. No witness, no lock profiling. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/sx.h>
#include <sys/rwlock.h>
#include <sys/condvar.h>
#include <sys/proc.h>
#include <machine/atomic.h>
#include "../host/hc.h"
#include "kern.h"

#define SLICE 10000000LL                /* ns */

volatile u_int bsd_lock_slices;         /* waits that ran out their slice (a lost wakeup's sign) */

static long long slice_ns(void)
{
    static long long ns;
    if (!ns) {
        const char *e = hc_getenv("BSD_LOCK_SLICE_MS");   /* (tests: a lost wakeup made a stall) */
        long long ms = 0;
        for (; e && *e >= '0' && *e <= '9'; e++)
            ms = ms * 10 + (*e - '0');
        ns = ms ? ms * 1000000 : SLICE;
    }
    return ns;
}

void bsd_lockwait(volatile uintptr_t *w, uintptr_t val)
{
    if (hc_wait((volatile int *)w, (int)(uint32_t)val, slice_ns()) == 1 && *w == val)
        atomic_add_int(&bsd_lock_slices, 1);
}

void bsd_lockwake(volatile uintptr_t *w)
{
    hc_wake((volatile int *)w, -1);
}

/* the classes (LOCK_CLASS: cv_wait, sleepq and msleep's interlock): 1 mtx
   (sleep), 2 mtx (spin), 3 sx, 4 rw, as FreeBSD numbers them */
#define CLASS(i) ((unsigned)(i) << LO_CLASSSHIFT)
static void lk_mtx(struct lock_object *lo, uintptr_t how);
static uintptr_t ul_mtx(struct lock_object *lo);
static void lk_sx(struct lock_object *lo, uintptr_t how);
static uintptr_t ul_sx(struct lock_object *lo);
static void lk_rw(struct lock_object *lo, uintptr_t how);
static uintptr_t ul_rw(struct lock_object *lo);
struct lock_class lock_class_mtx_sleep = { .lc_name = "sleep mutex", .lc_flags = LC_SLEEPLOCK, .lc_lock = lk_mtx, .lc_unlock = ul_mtx };
struct lock_class lock_class_mtx_spin = { .lc_name = "spin mutex", .lc_flags = LC_SPINLOCK, .lc_lock = lk_mtx, .lc_unlock = ul_mtx };
struct lock_class lock_class_sx = { .lc_name = "sx", .lc_flags = LC_SLEEPLOCK, .lc_lock = lk_sx, .lc_unlock = ul_sx };
struct lock_class lock_class_rw = { .lc_name = "rw", .lc_flags = LC_SLEEPLOCK, .lc_lock = lk_rw, .lc_unlock = ul_rw };
struct lock_class *lock_classes[LOCK_CLASS_MAX + 1] = {
    NULL, &lock_class_mtx_sleep, &lock_class_mtx_spin, &lock_class_sx, &lock_class_rw };

struct mtx Giant;
MTX_SYSINIT(Giant, &Giant, "Giant", MTX_DEF | MTX_RECURSE);

/* ---- mtx ---- */

#define M(c) __containerof((c), struct mtx, mtx_lock)

void _mtx_init(volatile uintptr_t *c, const char *name, const char *type, int opts)
{
    struct mtx *m = M(c);
    (void)type;
    m->lock_object.lo_name = name;
    m->lock_object.lo_flags = LO_INITIALIZED | ((opts & MTX_RECURSE) ? LO_RECURSABLE : 0) |
                              CLASS((opts & MTX_SPIN) ? 2 : 1);
    m->lock_object.lo_data = 0;
    *c = MTX_UNOWNED;
}

void _mtx_destroy(volatile uintptr_t *c)
{
    M(c)->lock_object.lo_flags &= ~LO_INITIALIZED;
    *c = MTX_DESTROYED;
}

void mtx_sysinit(const void *arg)
{
    const struct mtx_args *a = arg;
    mtx_init((struct mtx *)a->ma_mtx, a->ma_desc, NULL, a->ma_opts);
}

static void mtx_get(volatile uintptr_t *c)
{
    uintptr_t td = (uintptr_t)curthread, v;
    struct mtx *m = M(c);
    if ((*c & ~MTX_FLAGMASK) == td) {
        if (!(m->lock_object.lo_flags & LO_RECURSABLE))
            panic("mutex %s recursed", m->lock_object.lo_name);
        m->lock_object.lo_data++;
        atomic_set_ptr(c, MTX_RECURSED);
        return;
    }
    for (;;) {
        v = *c;
        if (v == MTX_UNOWNED) {
            if (atomic_cmpset_acq_ptr(c, MTX_UNOWNED, td))
                return;
            continue;
        }
        if (!(v & MTX_WAITERS) && !atomic_cmpset_ptr(c, v, v | MTX_WAITERS))
            continue;
        bsd_lockwait(c, v | MTX_WAITERS);
    }
}

static int mtx_try(volatile uintptr_t *c)
{
    uintptr_t td = (uintptr_t)curthread;
    struct mtx *m = M(c);
    if ((*c & ~MTX_FLAGMASK) == td && (m->lock_object.lo_flags & LO_RECURSABLE)) {
        m->lock_object.lo_data++;
        atomic_set_ptr(c, MTX_RECURSED);
        return 1;
    }
    return atomic_cmpset_acq_ptr(c, MTX_UNOWNED, td);
}

static void mtx_put(volatile uintptr_t *c)
{
    struct mtx *m = M(c);
    if (m->lock_object.lo_data) {
        if (--m->lock_object.lo_data == 0)
            atomic_clear_ptr(c, MTX_RECURSED);
        return;
    }
    uintptr_t v = atomic_swap_ptr(c, MTX_UNOWNED);
    if (v & MTX_WAITERS)
        bsd_lockwake(c);
}

void __mtx_lock_flags(volatile uintptr_t *c, int opts, const char *file, int line) { (void)opts; (void)file; (void)line; mtx_get(c); }
void __mtx_unlock_flags(volatile uintptr_t *c, int opts, const char *file, int line) { (void)opts; (void)file; (void)line; mtx_put(c); }
void __mtx_lock_spin_flags(volatile uintptr_t *c, int opts, const char *file, int line) { (void)opts; (void)file; (void)line; mtx_get(c); }
void __mtx_unlock_spin_flags(volatile uintptr_t *c, int opts, const char *file, int line) { (void)opts; (void)file; (void)line; mtx_put(c); }
int _mtx_trylock_flags_(volatile uintptr_t *c, int opts, const char *file, int line) { (void)opts; (void)file; (void)line; return mtx_try(c); }
int __mtx_trylock_spin_flags(volatile uintptr_t *c, int opts, const char *file, int line) { (void)opts; (void)file; (void)line; return mtx_try(c); }
void __mtx_assert(const volatile uintptr_t *c, int what, const char *file, int line) { (void)c; (void)what; (void)file; (void)line; }

/* ---- sx and rw: the same scheme. Shared: SX_LOCK_SHARED (1) and the
   count from bit 5 (SX_SHARERS_SHIFT; RW_READERS_SHIFT the same).
   Exclusive: the owner, flags in the low 5 bits, RECURSED (0x10) while
   recursed (sx_recursed, rw_recursed read it). Waiters: one bit, everyone
   woken. ---- */

#define SH 1
#define WAIT 2                          /* (SX_LOCK_SHARED_WAITERS, RW_LOCK_READ_WAITERS) */
#define RECURSED 0x10                   /* (SX_LOCK_RECURSED, RW_LOCK_WRITER_RECURSED) */
#define ONE (1UL << 5)
#define FREE SH                         /* (SX_LOCK_UNLOCKED, RW_UNLOCKED: no sharers, shared) */
#define OWNER(v) ((v) & ~(uintptr_t)0x1F)
CTASSERT(ONE == SX_ONE_SHARER && ONE == RW_ONE_READER && RECURSED == SX_LOCK_RECURSED &&
         RECURSED == RW_LOCK_WRITER_RECURSED && FREE == SX_LOCK_UNLOCKED && FREE == RW_UNLOCKED);

static void x_get(volatile uintptr_t *w, struct lock_object *lo)
{
    uintptr_t td = (uintptr_t)curthread, v;
    if (!(*w & SH) && OWNER(*w) == td) {
        if (!(lo->lo_flags & LO_RECURSABLE))
            panic("lock %s recursed", lo->lo_name);
        lo->lo_data++;
        atomic_set_ptr(w, RECURSED);
        return;
    }
    for (;;) {
        v = *w;
        if (v == FREE) {
            if (atomic_cmpset_acq_ptr(w, FREE, td))
                return;
            continue;
        }
        if (!(v & WAIT) && !atomic_cmpset_ptr(w, v, v | WAIT))
            continue;
        bsd_lockwait(w, v | WAIT);
    }
}

static int x_try(volatile uintptr_t *w, struct lock_object *lo)
{
    uintptr_t td = (uintptr_t)curthread;
    if (!(*w & SH) && OWNER(*w) == td && (lo->lo_flags & LO_RECURSABLE)) {
        lo->lo_data++;
        atomic_set_ptr(w, RECURSED);
        return 1;
    }
    return atomic_cmpset_acq_ptr(w, FREE, td);
}

static void x_put(volatile uintptr_t *w, struct lock_object *lo)
{
    if (lo->lo_data) {
        if (--lo->lo_data == 0)
            atomic_clear_ptr(w, RECURSED);
        return;
    }
    uintptr_t v = atomic_swap_ptr(w, FREE);
    if (v & WAIT)
        bsd_lockwake(w);
}

static void s_get(volatile uintptr_t *w)
{
    for (;;) {
        uintptr_t v = *w;
        if (v & SH) {
            if (atomic_cmpset_acq_ptr(w, v, v + ONE))
                return;
            continue;
        }
        if (!(v & WAIT) && !atomic_cmpset_ptr(w, v, v | WAIT))
            continue;
        bsd_lockwait(w, v | WAIT);
    }
}

static int s_try(volatile uintptr_t *w)
{
    uintptr_t v = *w;
    return (v & SH) && atomic_cmpset_acq_ptr(w, v, v + ONE);
}

static void s_put(volatile uintptr_t *w)
{
    for (;;) {
        uintptr_t v = *w, n = v - ONE;
        if (OWNER(n) == 0)
            n = FREE;                   /* the last sharer: free, waiters woken */
        if (atomic_cmpset_rel_ptr(w, v, n)) {
            if (n == FREE && (v & WAIT))
                bsd_lockwake(w);
            return;
        }
    }
}

static void lo_init(struct lock_object *lo, const char *name, int recurse, int class)
{
    lo->lo_name = name;
    lo->lo_flags = LO_INITIALIZED | (recurse ? LO_RECURSABLE : 0) | CLASS(class);
    lo->lo_data = 0;
}

void sx_init_flags(struct sx *sx, const char *d, int o) { lo_init(&sx->lock_object, d, o & SX_RECURSE, 3); sx->sx_lock = FREE; }
void sx_destroy(struct sx *sx) { sx->lock_object.lo_flags &= ~LO_INITIALIZED; sx->sx_lock = SX_LOCK_DESTROYED; }
void sx_sysinit(const void *arg) { const struct sx_args *a = arg; sx_init_flags(a->sa_sx, a->sa_desc, a->sa_flags); }
int _sx_xlock(struct sx *sx, int opts, const char *file, int line) { (void)opts; (void)file; (void)line; x_get(&sx->sx_lock, &sx->lock_object); return 0; }
void _sx_xunlock(struct sx *sx, const char *file, int line) { (void)file; (void)line; x_put(&sx->sx_lock, &sx->lock_object); }
int _sx_slock(struct sx *sx, int opts, const char *file, int line) { (void)opts; (void)file; (void)line; s_get(&sx->sx_lock); return 0; }
void _sx_sunlock(struct sx *sx, const char *file, int line) { (void)file; (void)line; s_put(&sx->sx_lock); }
int sx_try_xlock_(struct sx *sx, const char *file, int line) { (void)file; (void)line; return x_try(&sx->sx_lock, &sx->lock_object); }
int sx_try_slock_(struct sx *sx, const char *file, int line) { (void)file; (void)line; return s_try(&sx->sx_lock); }
int sx_try_upgrade_(struct sx *sx, const char *file, int line)
{
    (void)file; (void)line;
    return atomic_cmpset_acq_ptr(&sx->sx_lock, SH | ONE, (uintptr_t)curthread);
}
void sx_downgrade_(struct sx *sx, const char *file, int line)
{
    (void)file; (void)line;
    uintptr_t v = atomic_swap_ptr(&sx->sx_lock, SH | ONE);
    if (v & WAIT)
        bsd_lockwake(&sx->sx_lock);
}

#define RWW(c) (&__containerof((c), struct rwlock, rw_lock)->rw_lock)
#define RWO(c) (&__containerof((c), struct rwlock, rw_lock)->lock_object)
void _rw_init_flags(volatile uintptr_t *c, const char *name, int opts) { lo_init(RWO(c), name, opts & RW_RECURSE, 4); *c = FREE; }
void _rw_destroy(volatile uintptr_t *c) { RWO(c)->lo_flags &= ~LO_INITIALIZED; *c = RW_DESTROYED; }
void rw_sysinit(const void *arg) { const struct rw_args *a = arg; _rw_init_flags(&((struct rwlock *)a->ra_rw)->rw_lock, a->ra_desc, a->ra_flags); }
void _rw_wlock_cookie(volatile uintptr_t *c, const char *file, int line) { (void)file; (void)line; x_get(c, RWO(c)); }
void _rw_wunlock_cookie(volatile uintptr_t *c, const char *file, int line) { (void)file; (void)line; x_put(c, RWO(c)); }
int __rw_try_wlock(volatile uintptr_t *c, const char *file, int line) { (void)file; (void)line; return x_try(c, RWO(c)); }
void __rw_rlock(volatile uintptr_t *c, const char *file, int line) { (void)file; (void)line; s_get(c); }
int __rw_try_rlock(volatile uintptr_t *c, const char *file, int line) { (void)file; (void)line; return s_try(c); }
void _rw_runlock_cookie(volatile uintptr_t *c, const char *file, int line) { (void)file; (void)line; s_put(c); }

/* the classes' lock and unlock, for a sleep that drops the lock: how
   (what unlock returned) 1 for shared, 0 for exclusive */
static void lk_mtx(struct lock_object *lo, uintptr_t how) { (void)how; mtx_get(&((struct mtx *)lo)->mtx_lock); }
static uintptr_t ul_mtx(struct lock_object *lo) { mtx_put(&((struct mtx *)lo)->mtx_lock); return 0; }
static void lk_sx(struct lock_object *lo, uintptr_t how)
{
    struct sx *sx = (struct sx *)lo;
    if (how) s_get(&sx->sx_lock); else x_get(&sx->sx_lock, lo);
}
static uintptr_t ul_sx(struct lock_object *lo)
{
    struct sx *sx = (struct sx *)lo;
    if (sx->sx_lock & SH) { s_put(&sx->sx_lock); return 1; }
    x_put(&sx->sx_lock, lo);
    return 0;
}
static void lk_rw(struct lock_object *lo, uintptr_t how)
{
    struct rwlock *rw = (struct rwlock *)lo;
    if (how) s_get(&rw->rw_lock); else x_get(&rw->rw_lock, lo);
}
static uintptr_t ul_rw(struct lock_object *lo)
{
    struct rwlock *rw = (struct rwlock *)lo;
    if (rw->rw_lock & SH) { s_put(&rw->rw_lock); return 1; }
    x_put(&rw->rw_lock, lo);
    return 0;
}

/* ---- condvars: cv_waiters as a sequence number, bumped by each signal ---- */

void cv_init(struct cv *cvp, const char *desc) { cvp->cv_description = desc; cvp->cv_waiters = 0; }
void cv_destroy(struct cv *cvp) { (void)cvp; }

static int cv_sleep(struct cv *cvp, struct lock_object *lock, long long ns)
{
    int seq = cvp->cv_waiters;
    struct lock_class *class = LOCK_CLASS(lock);
    uintptr_t how = class->lc_unlock(lock);
    int t = hc_wait(&cvp->cv_waiters, seq, ns);
    class->lc_lock(lock, how);
    return t ? EWOULDBLOCK : 0;
}

void _cv_wait(struct cv *cvp, struct lock_object *lock) { cv_sleep(cvp, lock, -1); }
void _cv_wait_unlock(struct cv *cvp, struct lock_object *lock)
{
    int seq = cvp->cv_waiters;
    LOCK_CLASS(lock)->lc_unlock(lock);
    hc_wait(&cvp->cv_waiters, seq, -1);
}
int _cv_wait_sig(struct cv *cvp, struct lock_object *lock) { return cv_sleep(cvp, lock, -1); }
int _cv_timedwait_sbt(struct cv *cvp, struct lock_object *lock, sbintime_t sbt, sbintime_t pr, int flags)
{
    (void)pr; (void)flags;
    return cv_sleep(cvp, lock, sbttons(sbt));
}
int _cv_timedwait_sig_sbt(struct cv *cvp, struct lock_object *lock, sbintime_t sbt, sbintime_t pr, int flags)
{
    (void)pr; (void)flags;
    return cv_sleep(cvp, lock, sbttons(sbt));
}
void cv_signal(struct cv *cvp) { atomic_add_int(&cvp->cv_waiters, 1); hc_wake(&cvp->cv_waiters, 1); }
void cv_broadcastpri(struct cv *cvp, int pri) { (void)pri; atomic_add_int(&cvp->cv_waiters, 1); hc_wake(&cvp->cv_waiters, -1); }

/* ---- the rest of rw, mtx and cv a module can call ---- */

int _rw_wowned(const volatile uintptr_t *c) { return !(*c & SH) && OWNER(*c) == (uintptr_t)curthread; }

int __rw_try_upgrade(volatile uintptr_t *c, const char *file, int line)
{
    (void)file; (void)line;
    /* the only reader: shared, one sharer (waiters bit kept) */
    uintptr_t v = *c;
    return (v & SH) && OWNER(v) == ONE && atomic_cmpset_acq_ptr(c, v, (uintptr_t)curthread | (v & WAIT));
}

void __rw_downgrade(volatile uintptr_t *c, const char *file, int line)
{
    (void)file; (void)line;
    uintptr_t v = atomic_swap_ptr(c, SH | ONE);
    if (v & WAIT)
        bsd_lockwake(c);                /* (readers waiting may share now) */
}

void mtx_wait_unlocked(struct mtx *m)
{
    while (m->mtx_lock != MTX_UNOWNED)
        bsd_lockwait(&m->mtx_lock, m->mtx_lock);
}
void mtx_spin_wait_unlocked(struct mtx *m) { mtx_wait_unlocked(m); }

int _cv_wait_sig_unlock(struct cv *cvp, struct lock_object *lock)
{
    _cv_wait_unlock(cvp, lock);
    return 0;
}

/* pools: mutexes by address, hashed */
struct mtx_pool {
    int n, next;
    struct mtx m[];
};

struct mtx_pool *mtx_pool_create(const char *mtx_name, int pool_size, int opts)
{
    struct mtx_pool *p = hc_malloc(sizeof *p + (size_t)pool_size * sizeof(struct mtx));
    if (!p)
        panic("mtx_pool_create: no memory");
    p->n = pool_size;
    p->next = 0;
    for (int i = 0; i < pool_size; i++)
        mtx_init(&p->m[i], mtx_name, NULL, opts);
    return p;
}

void mtx_pool_destroy(struct mtx_pool **poolp)
{
    hc_free(*poolp);
    *poolp = NULL;
}

struct mtx *mtx_pool_find(struct mtx_pool *pool, void *ptr)
{
    uintptr_t h = (uintptr_t)ptr;
    return &pool->m[((h >> 6) ^ (h >> 12)) % (uintptr_t)pool->n];
}

struct mtx *mtx_pool_alloc(struct mtx_pool *pool)
{
    return &pool->m[(u_int)atomic_fetchadd_int(&pool->next, 1) % (u_int)pool->n];
}

/* Rainyday: the finer locks beside the big kernel lock (0192).
   CONFIG_BIGLOCK=y (the default) leaves the big lock alone: these compile
   to nothing and nothing runs without it but the calls that need no lock
   at all. CONFIG_BIGLOCK=n: real spinlocks, and the paths that take them
   instead of the big lock (futex wakes, for a start).
   The kernel runs with interrupts off (system calls mask them; a trap
   leaves them off), so a holder is never interrupted by code that wants
   the same lock. Lock order: the big lock, then fw_lock (futex.c), then
   sched_lock (proc.c). Never sleep holding one. */
#ifndef RAINYDAY_SPIN_H
#define RAINYDAY_SPIN_H

#include "config.h"
#include "asm/cpu.h"
#include "asm/smp.h"
#include "panic.h"

struct spin {
    int word;
    int owner;                  /* the CPU holding it, plus 1 (a recursion is a panic) */
};

#ifdef CONFIG_BIGLOCK
#define FINE_LOCKS 0
static inline void spin_lock(struct spin *s) { (void)s; }
static inline void spin_unlock(struct spin *s) { (void)s; }
#else
#define FINE_LOCKS 1
static inline void spin_lock(struct spin *s)
{
    int me = cpu_index() + 1;
    if (__atomic_load_n(&s->owner, __ATOMIC_RELAXED) == me)
        panic("spin: a lock taken again by its holder");
    while (__atomic_exchange_n(&s->word, 1, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&s->word, __ATOMIC_RELAXED))
            cpu_relax();
    __atomic_store_n(&s->owner, me, __ATOMIC_RELAXED);
}
static inline void spin_unlock(struct spin *s)
{
    __atomic_store_n(&s->owner, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s->word, 0, __ATOMIC_RELEASE);
}
#endif

#endif

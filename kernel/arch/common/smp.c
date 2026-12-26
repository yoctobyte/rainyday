/* Rainyday: the big kernel lock, the CPUs' messages, idling and stopping,
   for the arches of arch/common/common.h. As arch/x86_64/smp.c, without
   the TLB shootdowns: how those are done is the arch's (tlb_wait). */
#include <stdint.h>
#include "asm/smp.h"
#include "asm/clock.h"
#include "asm/cpu.h"
#include "asm/io.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../kmalloc.h"
#include "../../kprintf.h"
#include "../../proc.h"
#include "common.h"

struct cpu cpus[MAXCPU];
int ncpu = 1;

static volatile int stopping;

static void stopped(void)
{
    __atomic_store_n(&cpus[cpu_index()].online, 0, __ATOMIC_SEQ_CST);
    for (;;)
        cpu_halt();
}

/* ---- the big kernel lock ---- */

static int bkl_word;                    /* 0 free, 1 taken */
static int bkl_owner = -1;              /* the CPU holding it */

/* another CPU frees the page tables this one was last on: done here too,
   as a waiter may hold the lock */
static void leave(struct cpu *c)
{
    tlb_poll();
    smp_park_poll();
    if (!c->flush)
        return;
    if (c->cr3 == c->flush_pml4)        /* (else on another process's by now: those stay) */
        vm_switch(vm_kernel_pml4());
    __atomic_store_n(&c->flush, 0, __ATOMIC_RELEASE);
}

static int bkl_waiters;                 /* CPUs spinning in bkl_lock (bkl_handover's cue) */

void bkl_lock(void)
{
    int me = cpu_index();
    if (__atomic_exchange_n(&bkl_word, 1, __ATOMIC_ACQUIRE)) {
        __atomic_add_fetch(&bkl_waiters, 1, __ATOMIC_RELAXED);
        do {
            while (__atomic_load_n(&bkl_word, __ATOMIC_RELAXED)) {
                leave(&cpus[me]);
                if (stopping)
                    stopped();
                cpu_relax();
            }
        } while (__atomic_exchange_n(&bkl_word, 1, __ATOMIC_ACQUIRE));
        __atomic_sub_fetch(&bkl_waiters, 1, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&bkl_owner, me, __ATOMIC_RELAXED);
    bkl_taken();
}

/* (yield) the lock to a CPU that waits for it, if one does: as x86's (ticket 0170) */
void bkl_handover(void)
{
    static uint64_t since[MAXCPU];      /* each CPU's last handover (or the first look) */
    int me = cpu_index();
    uint64_t now = clock_ns();
    if (!__atomic_load_n(&bkl_waiters, __ATOMIC_RELAXED)) {
        since[me] = now;
        return;
    }
    /* away from the lock for an eighth of the time it was held since the
       last handover (20 us .. 1 ms): with one lock, letting a waiter in
       for one call is not a share of the CPU */
    uint64_t held = now - since[me], give = held / 8;
    give = give < 20000 ? 20000 : give > 1000000 ? 1000000 : give;
    bkl_unlock();
    while (clock_ns() - now < give) {
        leave(&cpus[me]);
        if (stopping)
            stopped();
        cpu_relax();
    }
    bkl_lock();
    since[me] = clock_ns();
}

void bkl_unlock(void)
{
    __atomic_store_n(&bkl_owner, -1, __ATOMIC_RELAXED);
    __atomic_store_n(&bkl_word, 0, __ATOMIC_RELEASE);
}

int bkl_mine(void)
{
    return __atomic_load_n(&bkl_owner, __ATOMIC_RELAXED) == cpu_index();
}

void tlb_release(uint64_t pml4)
{
    int me = cpu_index(), asked[MAXCPU];
    if (ncpu < 2)
        return;
    for (int i = 0; i < MAXCPU; i++) {
        asked[i] = i != me && cpus[i].online && cpus[i].cr3 == pml4;
        if (asked[i]) {
            cpus[i].flush_pml4 = pml4;
            __atomic_store_n(&cpus[i].flush, 1, __ATOMIC_SEQ_CST);
            ipi_send(i, IPI_FLUSH);
        }
    }
    for (int i = 0; i < MAXCPU; i++)
        while (asked[i] && __atomic_load_n(&cpus[i].flush, __ATOMIC_ACQUIRE))
            cpu_relax();
}

/* ---- messages between CPUs ---- */

void smp_ipi(int what)
{
    if (what == IPI_FLUSH)
        leave(this_cpu);
    else if (what == IPI_STOP && stopping)
        stopped();
}

/* power off, restart, panic: every other CPU halted for good. One in user
   mode or idle takes the message; one waiting for the big lock looks at
   stopping itself; none holds it but the caller */
void smp_stop_others(void)
{
    if (ncpu <= 1 || stopping)
        return;
    __atomic_store_n(&stopping, 1, __ATOMIC_SEQ_CST);
    int me = cpu_index(), left = 1;
    for (int i = 0; i < MAXCPU; i++)
        if (i != me && cpus[i].online)
            ipi_send(i, IPI_STOP);
    for (uint64_t until = clock_ns() + 100000000ULL; left && clock_ns() < until; ) {
        left = 0;
        for (int i = 0; i < MAXCPU; i++)
            left += i != me && cpus[i].online;
        cpu_relax();
    }
    if (left)
        kprintf("rainyday: %d of %d other CPUs did not stop\n", left, ncpu - 1);
}

/* (as x86-64's: an idle CPU awake a while before it halts, ticket 0157) */
#define IDLE_POLL_NS 50000

int idle_poll(void)
{
    struct cpu *c = this_cpu;
    if (ncpu < 2)
        return 0;
    __atomic_store_n(&c->polling, 1, __ATOMIC_SEQ_CST);
    for (uint64_t until = clock_ns() + IDLE_POLL_NS; c->idle && clock_ns() < until; )
        cpu_relax();
    __atomic_store_n(&c->polling, 0, __ATOMIC_SEQ_CST);
    return !__atomic_load_n(&c->idle, __ATOMIC_SEQ_CST);
}

void smp_kick(void)
{
    if (ncpu < 2)
        return;
    /* the first idle CPU that may run something queued (a thread's
       affinity may leave out the first idle one) */
    for (int i = 0; i < MAXCPU; i++)
        if (cpus[i].online && cpus[i].idle && proc_any_runnable(1ULL << i)) {
            __atomic_store_n(&cpus[i].idle, 0, __ATOMIC_SEQ_CST);  /* (one message is enough) */
            if (!__atomic_load_n(&cpus[i].polling, __ATOMIC_SEQ_CST))
                ipi_send(i, IPI_RESCHED);
            return;
        }
}

/* ---- starting the others: the arch's smp_start, with these ---- */

uint64_t smp_stack(void)
{
    uint8_t *s = kmalloc(KSTACK_SIZE);
    return s ? ((uint64_t)s + KSTACK_SIZE) & ~15UL : 0;
}

/* it takes the lock to count itself in: let it */
int smp_wait_for(int cpu)
{
    uint64_t until = clock_ns() + 1000000000;
    bkl_unlock();
    while (!cpus[cpu].online && clock_ns() < until)
        cpu_relax();
    bkl_lock();
    return cpus[cpu].online ? 0 : -1;
}

void smp_joined(void)
{
    struct cpu *c = this_cpu;
    bkl_lock();
    c->ticks = ticks;
    c->since = clock_ns();
    timer_cpu_init();
    c->online = 1;
    ncpu++;
    scheduler();
}

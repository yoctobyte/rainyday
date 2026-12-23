/* Rainyday mips: more than one CPU. In the kernel $gp (which code built without
   abicalls and small data leaves alone) points at the CPU's struct
   cpu_entry. One lock, the big kernel lock, is held by whichever CPU runs
   kernel code. TLB maintenance on the other CPUs is by message (tlb.c). */
#ifndef RAINYDAY_ASM_SMP_H
#define RAINYDAY_ASM_SMP_H

#define CE_KSP      0
#define CE_INDEX    8
#define CE_T0       16
#define CE_T1       24
#define CE_SP       32
#define CE_EPC      40
#define CE_ADDR     48
#define CE_CAUSE    56
#define CE_STATUS   64
#define CPU_ENTRY_SHIFT 7

#ifndef __ASSEMBLER__
#include <stdint.h>
#include "asm/layout.h"

#define MAXCPU 16

struct proc;

struct cpu {
    struct proc *cur;                   /* running here; 0 in the scheduler */
    uint64_t sched_ctx;                 /* the scheduler loop's saved stack */
    int need_resched;
    volatile int idle;                  /* halted, with nothing to run */
    volatile int polling;               /* idle, but awake a while first (idle_poll) */
    volatile int online;
    volatile int flush;                 /* asked by another CPU: leave the page tables it is on */
    uint64_t id;                        /* its number, as the hardware names it */
    uint64_t cr3;                       /* the user page tables loaded (vm_kernel_pml4(): none) */
    uint64_t ticks;                     /* the tick count this CPU's timer last saw */
    uint64_t user_ns, sys_ns;           /* its time in user mode / the kernel */
    uint64_t since;                     /* (clock_ns) when it came online */
};

extern struct cpu cpus[MAXCPU];
extern int ncpu;                        /* online */

/* what entry.S finds a CPU's kernel stack by, and keeps an exception's
   registers in before it has the stack */
struct cpu_entry {
    uint64_t ksp;                       /* the top of the kernel stack to enter on */
    uint64_t index;
    uint64_t t0, t1, sp, epc, addr, cause, status;
    uint64_t pad[7];
};
_Static_assert(sizeof(struct cpu_entry) == 1 << CPU_ENTRY_SHIFT, "entry.S");
_Static_assert(__builtin_offsetof(struct cpu_entry, status) == CE_STATUS, "entry.S");
extern struct cpu_entry cpu_entries[MAXCPU];

static inline int cpu_index(void)
{
    uint64_t i;
    __asm__ volatile ("ld %0, 8($28)" : "=r"(i));       /* (struct cpu_entry's index) */
    return (int)i;
}

#define this_cpu (&cpus[cpu_index()])

void smp_start(void);                   /* the other CPUs (after the interrupts are set up) */
void smp_kick(void);                    /* work for a halted CPU: wake one */
void smp_stop_others(void);             /* power off, restart, panic: the others halted */

void bkl_lock(void);
void bkl_unlock(void);
int bkl_mine(void);                     /* this CPU holds it */
void bkl_handover(void);                /* to a CPU waiting for it, if any (yield) */

void tlb_release(uint64_t pml4);        /* pml4 is about to be freed: no CPU may keep it */
#endif

#endif

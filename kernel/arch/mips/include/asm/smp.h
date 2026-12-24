/* Rainyday mips: the CPUs. Which one this is is kept in Context's upper bits,
   which every MIPS32 CPU has for software (smp.c: starting more than one). */
#ifndef RAINYDAY_ASM_SMP_H
#define RAINYDAY_ASM_SMP_H

#define CE_KSP      0
#define CE_T0       4
#define CE_T1       8
#define CE_SP       12
#define CE_EPC      16
#define CE_ADDR     20
#define CE_CAUSE    24
#define CE_STATUS   28
#define CE_PGD      32                  /* the program's top table, in the direct map (boot.S's refill) */
#define CE_SHIFT    6                   /* 64 bytes each */
#define CONTEXT_CPU_SHIFT 23

#ifndef __ASSEMBLER__
#include <stdint.h>
#include "asm/layout.h"

#define MAXCPU 8

struct proc;

struct cpu {
    struct proc *cur;                   /* running here; 0 in the scheduler */
    uint64_t sched_ctx;                 /* the scheduler loop's saved stack */
    int need_resched;
    volatile int idle;                  /* halted, with nothing to run */
    volatile int polling;               /* idle, but awake a while first (idle_poll) */
    volatile int online;
    volatile int flush;                 /* asked by another CPU: leave the page tables */
    volatile uint64_t flush_pml4;       /* (which: it may have loaded others since) */
    uint64_t id;                        /* its number, as the hardware names it */
    uint64_t cr3;                       /* the user page tables loaded (vm_kernel_pml4(): none) */
    uint64_t ticks;                     /* the tick count this CPU's timer last saw */
    uint64_t user_ns, sys_ns;           /* its time in user mode / the kernel */
    uint64_t since;                     /* (clock_ns) when it came online */
};

extern struct cpu cpus[MAXCPU];
extern int ncpu;                        /* online */

/* where entry.S finds the kernel stack, and keeps an exception's registers
   before it has it */
struct cpu_entry { uint32_t ksp, t0, t1, sp, epc, addr, cause, status, pgd, pad[7]; };
_Static_assert(__builtin_offsetof(struct cpu_entry, status) == CE_STATUS, "entry.S");
extern struct cpu_entry cpu_entries[MAXCPU];

static inline int cpu_index(void)
{
    uint32_t v;
    __asm__ volatile ("mfc0 %0, $4" : "=r"(v));         /* (asked each time: swtch may return on another) */
    return (int)(v >> CONTEXT_CPU_SHIFT);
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

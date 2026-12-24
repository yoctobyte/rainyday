/* Rainyday riscv64: more than one CPU ("hart"). In the kernel tp points at the
   CPU's struct cpu_entry, which entry.S needs too (in a program tp is its
   TLS). One lock, the big kernel lock, is held by whichever CPU runs kernel
   code: taken on the way in from user mode (and by an idle CPU an interrupt
   wakes), given back on the way out. TLB maintenance on the other CPUs is
   the firmware's to do (SBI's remote fences), so no messages for it; only a
   CPU still on the tables of a process that is gone is asked to leave them. */
#ifndef RAINYDAY_ASM_SMP_H
#define RAINYDAY_ASM_SMP_H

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
    volatile int flush;                 /* asked by another CPU: leave the page tables */
    volatile uint64_t flush_pml4;       /* (which: it may have loaded others since) */
    uint64_t hart;                      /* its number, as the firmware and the device tree name it */
    uint64_t cr3;                       /* the user page tables loaded (vm_kernel_pml4(): none) */
    uint64_t ticks;                     /* the tick count this CPU's timer last saw */
    uint64_t user_ns, sys_ns;           /* its time in user mode / the kernel */
    uint64_t since;                     /* (clock_ns) when it came online */
};

extern struct cpu cpus[MAXCPU];
extern int ncpu;                        /* online */

/* what entry.S finds a CPU's kernel stack by; tp in the kernel, sscratch in a program */
struct cpu_entry {
    unsigned long ksp;                  /* the top of the kernel stack to enter on */
    unsigned long usp;                  /* (the program's sp, for a moment) */
    unsigned long index;
    uint8_t pad[64 - 3 * sizeof(unsigned long)];
};
extern struct cpu_entry cpu_entries[MAXCPU];

static inline int cpu_index(void)
{
    unsigned long i;                    /* (struct cpu_entry's index) */
#if __riscv_xlen == 64
    __asm__ volatile ("ld %0, 16(tp)" : "=r"(i));
#else
    __asm__ volatile ("lw %0, 8(tp)" : "=r"(i));
#endif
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

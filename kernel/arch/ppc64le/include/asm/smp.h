/* Rainyday ppc64le: more than one CPU. In the kernel r13 (a program's TLS
   pointer; the compiler leaves it alone) points at the CPU's struct cpu_entry,
   as SPRG0 always does. One lock, the big kernel lock, is held by whichever
   CPU runs kernel code: taken on the way in from user mode (and by an idle
   CPU an interrupt wakes), given back on the way out. TLB maintenance on the
   other CPUs is by message (arch/common/tlb.c). */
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
    uint64_t id;                        /* its number, as the hardware and the device tree name it */
    uint64_t cr3;                       /* the user page tables loaded (vm_kernel_pml4(): none) */
    uint64_t ticks;                     /* the tick count this CPU's timer last saw */
    uint64_t user_ns, sys_ns;           /* its time in user mode / the kernel */
    uint64_t since;                     /* (clock_ns) when it came online */
};

extern struct cpu cpus[MAXCPU];
extern int ncpu;                        /* online */

/* what entry.S finds a CPU's kernel stack by; r13 in the kernel, SPRG0 always */
struct cpu_entry {
    uint64_t ksp;                       /* the top of the kernel stack to enter on */
    uint64_t toc;                       /* the kernel's r2 */
    uint64_t index;
    uint64_t handler;                   /* trap_entry */
    uint64_t save[5];                   /* on the way in: r9..r12, CR */
    uint64_t l1d_flush;                 /* on the way out to a program (entry.S): 0 no, 1 ORI, 2 TRIG2 (cpuinfo.c) */
    uint64_t entry_flush;               /* on the way in from one, the same way */
    uint64_t copy_flush;                /* after each copy from or to one (uaccess.S) */
    uint64_t pad[4];
};
extern struct cpu_entry cpu_entries[MAXCPU];

static inline int cpu_index(void)
{
    uint64_t i;
    __asm__ volatile ("ld %0, 16(13)" : "=r"(i));       /* (struct cpu_entry's index) */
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

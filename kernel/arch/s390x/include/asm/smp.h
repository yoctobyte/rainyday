/* Rainyday s390x: more than one CPU. A CPU's own page (its prefix
   area) is at LOWCORE for each. One lock, the big
   kernel lock, is held by whichever CPU runs kernel code: taken on the way in
   from user mode (and by an idle CPU an interrupt wakes), given back on the
   way out. The TLB instructions reach every CPU by themselves (vm.c). */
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
    uint64_t id;                        /* its address, as SIGP takes it */
    uint64_t cr3;                       /* the user page tables loaded (vm_kernel_pml4(): none) */
    uint64_t ticks;                     /* the tick count this CPU's timer last saw */
    uint64_t user_ns, sys_ns;           /* its time in user mode / the kernel */
    uint64_t since;                     /* (clock_ns) when it came online */
};

extern struct cpu cpus[MAXCPU];
extern int ncpu;                        /* online */

/* A CPU's prefix area, real 0 to 0x1FFF: what the hardware stores at an
   interruption and the PSWs it goes to, then ours */
struct lowcore {
    uint8_t hw1[0x80];
    uint32_t ext_param;                 /* 0x80 */
    uint16_t ext_cpu, ext_code;
    uint8_t hw2[0x1A0 - 0x88];
    uint64_t restart_new[2], ext_new[2], svc_new[2], pgm_new[2], mcheck_new[2], io_new[2];
    uint64_t save[16];                  /* 0x200 */
    uint32_t save_acrs[16];             /* 0x280 */
    uint64_t ret_psw[2];                /* 0x2C0 */
    uint64_t ksp;                       /* 0x2D0: the top of the kernel stack to enter on */
    uint64_t index;
    uint32_t guard[2];                  /* 0x2E0: a0, a1 in the kernel (canary.c) */
    uint8_t limit_branches;             /* 0x2E8: 1: no branch prediction in the kernel (cpuinfo.c) */
};
_Static_assert(__builtin_offsetof(struct lowcore, limit_branches) == 0x2E8, "entry.S");
_Static_assert(__builtin_offsetof(struct lowcore, save) == 0x200 && __builtin_offsetof(struct lowcore, guard) == 0x2E0, "entry.S");
#define THIS_LOWCORE ((volatile struct lowcore *)LOWCORE)

static inline int cpu_index(void) { return (int)THIS_LOWCORE->index; }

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

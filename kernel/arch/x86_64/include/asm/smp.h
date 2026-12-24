/* Rainyday x86-64: more than one CPU. Each has its own TSS (the task register
   tells which CPU code runs on), its own syscall entry, its own scheduler
   loop and current process. One lock, the big kernel lock, is held by
   whichever CPU runs kernel code: taken on the way in from user mode (and
   by an idle CPU an interrupt wakes), given back on the way out. */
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
    volatile int polling;               /* idle, but awake a while first (idle_poll): no IPI needed */
    volatile int online;
    volatile int flush;                 /* asked by another CPU: 1 reload CR3, 2 leave it */
    volatile uint64_t flush_pml4;       /* (2: the tables to leave; another loaded since: only reloaded) */
    uint32_t apic_id;
    uint64_t cr3;                       /* the page tables loaded */
    uint64_t ticks;                     /* the tick count this CPU's timer last saw */
    uint64_t user_ns, sys_ns;           /* its time in user mode / the kernel */
    uint64_t since;                     /* (clock_ns) when it came online */
};

extern struct cpu cpus[MAXCPU];
extern int ncpu;                        /* online */

/* this CPU: its TSS's selector is TSS_SEL + 16 * index */
static inline int cpu_index(void)
{
    uint16_t t;
    __asm__ volatile ("str %0" : "=r"(t));
    return t >= TSS_SEL ? (t - TSS_SEL) >> 4 : 0;
}

#define this_cpu (&cpus[cpu_index()])

void smp_start(void);                   /* the other CPUs (after the APICs are set up) */
int tramp_setup(void (*entry)(void));   /* the start page at 0x7000 (real mode to 64-bit), going to entry */
void tramp_stack(uint64_t top);         /* the stack it starts entry on */
uint64_t vm_tramp_tables(void);         /* vm.c: tables for it: the kernel's, and the first GiB mapped 1:1 */
void smp_ipi(int vector);               /* a message from another CPU (trap) */
void smp_kick(void);                    /* work for a halted CPU: wake one */
void smp_stop_others(void);             /* power off, restart, panic: the others halted (NMI) */
void smp_stopped_here(void) __attribute__((noreturn));
extern volatile int smp_stopping;
#include "config.h"
#ifdef CONFIG_AML                       /* (suspend.c is the unit AML's) */
void smp_park_here(void);               /* (S3, suspend.c: an NMI while parking) */
extern volatile int smp_parking;
#else
#define smp_parking 0                   /* (no S3: never parking) */
static inline void smp_park_here(void) {}
#endif

void bkl_lock(void);
void bkl_unlock(void);
int bkl_mine(void);                     /* this CPU holds it */
void bkl_handover(void);                /* to a CPU waiting for it, if any (yield) */

void tlb_shoot(uint64_t pml4);          /* pml4's mappings changed (the kernel's: everyone's) */
void tlb_release(uint64_t pml4);        /* pml4 is about to be freed: no CPU may keep it */

#endif

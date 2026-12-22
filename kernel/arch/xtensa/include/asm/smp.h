/* Rainyday Xtensa: the CPUs. The ESP32-S3 has two cores; the second is not
   started yet, so this is one CPU with the same interface as the PC's: the
   big kernel lock is taken and given back the same way. */
#ifndef RAINYDAY_ASM_SMP_H
#define RAINYDAY_ASM_SMP_H

#include <stdint.h>

#define MAXCPU 2

struct proc;

struct cpu {
    struct proc *cur;                   /* running here; 0 in the scheduler */
    uint64_t sched_ctx;                 /* the scheduler loop's saved stack */
    int need_resched;
    volatile int idle;                  /* waiting, with nothing to run */
    volatile int online;
    uint64_t ticks;                     /* the tick count this CPU's timer last saw */
    uint64_t user_ns, sys_ns;           /* its time in user mode / the kernel */
    uint64_t since;                     /* (clock_ns) when it came online */
};

extern struct cpu cpus[MAXCPU];
extern int ncpu;                        /* online */

/* this CPU: PRID is 0xCDCD on the first core, 0xABAB on the second */
static inline int cpu_index(void)
{
    uint32_t id;
    __asm__ volatile ("rsr.prid %0" : "=a"(id));
    return (id >> 13) & 1;
}

#define this_cpu (&cpus[cpu_index()])

static inline void smp_kick(void) { }   /* (no other CPU to wake) */

void bkl_lock(void);
void bkl_unlock(void);
int bkl_mine(void);                     /* this CPU holds it */
void bkl_handover(void);                /* to a CPU waiting for it, if any (yield) */

#endif

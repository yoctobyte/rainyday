/* kprof: where the kernel's time goes (kprof.c) */
#ifndef KPROF_H
#define KPROF_H
#include <stdint.h>
struct proc;
extern int kprof_on;
void kprof_add(struct proc *p, int what, uint64_t ns);   /* what: syscall nr, 100000 + vector */
void kprof_hold(struct proc *p, int what); /* the big lock's holding from here is what's (0: let go) */
#define KPROF_HOLD_SYS   400000         /* + nr: held in syscall nr */
#define KPROF_HOLD_TRAP  500000         /* + vector: held in a trap or interrupt */
#define KPROF_HOLD_SCHED 600000
#define KPROF_WAKE  0x40000000          /* | the caller's address (low 26 bits): a wakeup of every poller */         /* held by the scheduler (choosing, switching, an idle CPU woken) */
void kprof_set(int run);                /* 1: clear and start; 0: stop */
int kprof_line(int k, char *b, int n);  /* the report's line k; 0 past the end */
#endif

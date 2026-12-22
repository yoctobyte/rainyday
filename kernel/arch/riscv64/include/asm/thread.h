/* Rainyday riscv64: what a thread has besides its registers (thread.c): the
   floating-point and vector state. (The TLS pointer is a register like the others.) */
#ifndef RAINYDAY_ASM_THREAD_H
#define RAINYDAY_ASM_THREAD_H

#include <stdint.h>

struct fpstate;
struct vstate;
struct thread_arch {
    struct fpstate *fp;         /* in the kstack block, 16-aligned */
    struct vstate *v;           /* after it; 0: the CPU has no vectors */
};

struct proc;

uint64_t arch_thread_extra(void);               /* what it adds to a kernel-stack block */
void arch_thread_init(struct proc *p, uint8_t *block);  /* a new thread: clean state, in block */
void arch_switch_in(struct proc *p);            /* p runs on this CPU now */
void arch_switch_out(struct proc *p);           /* p stops running: keep its state */
void arch_thread_fork(struct proc *c, struct proc *p, int settls, uint64_t tls);
void arch_thread_exec(struct proc *p);          /* a new program starts clean */
void arch_thread_sync(struct proc *p);          /* the CPU's state into p (a tracer reads it) */
struct trapframe;
uint64_t arch_initial_ctx(struct trapframe *tf); /* a new thread's first swtch: to fork_trampoline */
static inline int arch_tls_ok(uint64_t tls) { (void)tls; return 1; }   /* (a register: any value) */

#endif

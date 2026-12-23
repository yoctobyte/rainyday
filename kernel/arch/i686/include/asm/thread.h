/* Rainyday i686: what a thread has besides its registers (thread.c): the
   x87/SSE/AVX state and its three TLS segments (set_thread_area); FS and GS
   are in its frame. */
#ifndef RAINYDAY_ASM_THREAD_H
#define RAINYDAY_ASM_THREAD_H

#include <stdint.h>
#include "asm/layout.h"

struct thread_arch {
    uint8_t *fx;                /* the FPU area (fpu_size, 64-aligned), in the kstack block */
    uint64_t tls[3];            /* GDT descriptors */
    uint32_t fault_addr;        /* the last page fault's (a signal frame's cr2) */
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
#define ARCH_TLS_ERROR EINVAL                   /* what clone says if not */
int arch_tls_ok(uint64_t tls);                  /* may clone(CLONE_SETTLS) take it? (a struct user_desc's address) */

#endif

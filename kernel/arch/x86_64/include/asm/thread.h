/* Rainyday x86-64: what a thread has besides its registers (thread.c): the
   x87/SSE/AVX state and the TLS base registers. */
#ifndef RAINYDAY_ASM_THREAD_H
#define RAINYDAY_ASM_THREAD_H

#include <stdint.h>

struct thread_arch {
    uint8_t *fx;                /* the FPU area (fpu_size, 64-aligned), in the kstack block */
    uint64_t fs_base, gs_base;
    uint64_t tls[3];            /* set_thread_area's GDT descriptors (0201) */
    uint16_t ds, es, fs, gs;    /* the data selectors, kept across a switch (a compat-mode thread needs them) */
};

struct proc;

uint64_t arch_thread_extra(void);               /* what it adds to a kernel-stack block */
void arch_thread_init(struct proc *p, uint8_t *block);  /* a new thread: clean state, in block */
void arch_switch_in(struct proc *p);            /* p runs on this CPU now */
void arch_switch_out(struct proc *p);           /* p stops running: keep its state */
void arch_thread_fork(struct proc *c, struct proc *p, int settls, uint64_t tls);
void arch_thread_exec(struct proc *p);          /* a new program starts clean */
void arch_thread_sync(struct proc *p);          /* the CPU's state into p (a tracer reads it) */
int arch_user_sel_ok(const struct proc *p, uint16_t sel);     /* may p's ds/es/fs/gs hold sel? */
struct trapframe;
uint64_t arch_initial_ctx(struct trapframe *tf); /* a new thread's first swtch: to fork_trampoline */
/* may clone(CLONE_SETTLS) take tls? (the FS base: canonical, the user
   half; a bad one would fault in the scheduler's wrmsr) */
static inline int arch_tls_ok(uint64_t tls) { return tls < 0x0000800000000000ULL; }

#endif

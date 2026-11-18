/* Rainyday Xtensa: the register frame every entry into the kernel builds
   (entry.S), and how the portable code reads it. The windowed ABI: the
   frame holds the interrupted window's a0..a15; the windows older than it
   are spilled to their own stacks before the kernel runs C. */
#ifndef RAINYDAY_ASM_TRAP_H
#define RAINYDAY_ASM_TRAP_H

#include <stdint.h>

struct trapframe {
    uint32_t pc, ps, sar, exccause, excvaddr;
    uint32_t lbeg, lend, lcount;        /* the zero-overhead loop */
    uint32_t a[16];                     /* the interrupted window */
    uint32_t vector;                    /* SYSCALL_VECTOR, else what entry.S came for */
    uint32_t pad[3];                    /* (16-byte multiple) */
};

#define SYSCALL_VECTOR 0x100
#define SYSCALL_INSN_SIZE 3             /* the SYSCALL instruction */

/* A system call, Linux's Xtensa convention: the number in a2, the
   arguments in a6 a3 a4 a5 a8 a9, the result in a2. */
static inline uint64_t tf_nr(const struct trapframe *tf) { return tf->a[2]; }
static inline uint64_t tf_arg(const struct trapframe *tf, int i)
{
    static const unsigned char reg[6] = { 6, 3, 4, 5, 8, 9 };
    return tf->a[reg[i]];
}
static inline uint64_t tf_ret(const struct trapframe *tf) { return (uint64_t)(int64_t)(int32_t)tf->a[2]; }
static inline void tf_set_ret(struct trapframe *tf, uint64_t v) { tf->a[2] = (uint32_t)v; }
static inline int tf_in_syscall(const struct trapframe *tf) { return tf->vector == SYSCALL_VECTOR; }
/* the interrupted call runs again (entry.S stepped pc past it) */
static inline void tf_syscall_again(struct trapframe *tf, long nr)
{
    tf->a[2] = (uint32_t)nr;
    tf->pc -= SYSCALL_INSN_SIZE;
}
static inline uint64_t tf_sp(const struct trapframe *tf) { return tf->a[1]; }
static inline void tf_set_sp(struct trapframe *tf, uint64_t v) { tf->a[1] = (uint32_t)v; }
void tf_start_user(struct trapframe *tf, uint64_t entry, uint64_t sp);   /* (entry.S's PS) */
static inline int tf_pc_ok(const struct trapframe *tf) { (void)tf; return 1; }   /* (any pc only faults in the program) */
static inline void tf_no_step(struct trapframe *tf) { (void)tf; }        /* (no single step yet) */

#define USER_RED_ZONE 0                 /* the windowed ABI has none */
#define ARCH_SIGRETURN_TRAMPOLINE 1     /* a handler without sa_restorer returns to the kernel's (signal.c) */

void cpu_set_kernel_stack(uint64_t top);       /* where the next entry from user mode lands */
void trap(struct trapframe *tf);
long syscall_dispatch(struct trapframe *tf);
long arch_dispatch(struct trapframe *tf);       /* the calls only this arch has; -ENOSYS: none */
void user_return(struct trapframe *tf);         /* last stop before user mode */

/* entry.S: kernel context switch (the windows spilled first) */
void swtch(uint64_t *save, uint64_t load);
extern char fork_trampoline[];

#endif

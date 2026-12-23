/* Rainyday arm: the register frame every entry into the kernel builds
   (entry.S, at these offsets: TF_*). pc and cpsr are last: SRS stores and
   RFE loads them there. */
#ifndef RAINYDAY_ASM_TRAP_H
#define RAINYDAY_ASM_TRAP_H

#define TF_VECTOR   4
#define TF_FSR      8
#define TF_FAR      12
#define TF_ORIG_R0  16
#define TF_R0       20
#define TF_SP       72
#define TF_LR       76
#define TF_PC       80
#define TF_CPSR     84
#define TF_SIZE     88

/* vector: what entry.S came for */
#define VEC_UNDEF       0
#define VEC_IRQ         1
#define VEC_FIQ         2
#define VEC_PABT        3
#define VEC_DABT        4
#define VEC_UNUSED      5
#define SYSCALL_VECTOR  0x100

#ifndef __ASSEMBLER__
#include <stdint.h>
#include "asm/layout.h"

struct trapframe {
    uint32_t pad, vector, fsr, far;
    uint32_t orig_r0;                   /* a system call's first argument (r0 becomes the result) */
    uint32_t r[13];
    uint32_t sp, lr, pc, cpsr;
};
_Static_assert(sizeof(struct trapframe) == TF_SIZE && TF_SIZE % 8 == 0, "trapframe");
_Static_assert(__builtin_offsetof(struct trapframe, cpsr) == TF_CPSR, "trapframe");

#define PSR_USR       0x10u             /* the mode of programs */
#define PSR_T         0x20u             /* Thumb */
#define PSR_IT        0x0600FC00u       /* what is left of an IT block */
#define PSR_USER      0xFE0FFE20u       /* what a program may set: NZCVQ, GE, IT, E, T */
static inline int tf_user(const struct trapframe *tf) { return (tf->cpsr & 0xF) == 0; }

/* A system call, Linux's EABI convention: the number in r7, the arguments
   in r0..r5, the result in r0; the frame's pc is past the SVC. */
static inline uint64_t tf_nr(const struct trapframe *tf) { return tf->r[7]; }
static inline uint64_t tf_arg(const struct trapframe *tf, int i) { return i == 0 ? tf->orig_r0 : tf->r[i]; }
static inline void tf_set_nr(struct trapframe *tf, uint64_t v) { tf->r[7] = (uint32_t)v; }  /* (at a call's entry) */
static inline uint64_t tf_pc(const struct trapframe *tf) { return tf->pc; }
static inline uint64_t tf_ret(const struct trapframe *tf) { return (uint64_t)(int64_t)(int32_t)tf->r[0]; }
static inline void tf_set_ret(struct trapframe *tf, uint64_t v) { tf->r[0] = (uint32_t)v; }
static inline int tf_in_syscall(const struct trapframe *tf) { return tf->vector == SYSCALL_VECTOR; }
/* the interrupted call runs again when the frame is resumed */
static inline void tf_syscall_again(struct trapframe *tf, long nr)
{
    tf->r[7] = (uint32_t)nr;
    tf->r[0] = tf->orig_r0;
    tf->pc -= tf->cpsr & PSR_T ? 2 : 4;
}
static inline uint64_t tf_sp(const struct trapframe *tf) { return tf->sp; }
static inline void tf_set_sp(struct trapframe *tf, uint64_t v) { tf->sp = (uint32_t)v; }
/* a zeroed frame made to enter a new program at entry with stack sp (an odd
   entry: Thumb code) */
static inline void tf_start_user(struct trapframe *tf, uint64_t entry, uint64_t sp)
{
    tf->pc = (uint32_t)entry & ~1u;
    tf->sp = (uint32_t)sp;
    tf->cpsr = PSR_USR | (entry & 1 ? PSR_T : 0);
}
static inline int tf_pc_ok(const struct trapframe *tf) { (void)tf; return 1; }   /* (any pc faults in the program) */
static inline void tf_no_step(struct trapframe *tf) { (void)tf; }        /* (no single step on ARMv7) */

#define USER_RED_ZONE 0                 /* the ABI has none */

/* (the stack an entry from user mode lands on is where the last exit left
   SP: past the frame, the top of the process's kernel stack) */
static inline void cpu_set_kernel_stack(uint64_t top) { (void)top; }
void cpu_init(void);                    /* this CPU's features (cpu.c) */
void trap(struct trapframe *tf);
long syscall_dispatch(struct trapframe *tf);
long arch_dispatch(struct trapframe *tf);       /* the calls only this arch has; -ENOSYS: none */
void user_return(struct trapframe *tf);  /* last stop before user mode */

/* entry.S: kernel context switch */
void swtch(uint64_t *save, uint64_t load);
extern char fork_trampoline[];
#endif

#endif

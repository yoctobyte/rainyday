/* Rainyday aarch64: the register frame every entry into the kernel builds
   (entry.S, at these offsets: TF_*). */
#ifndef RAINYDAY_ASM_TRAP_H
#define RAINYDAY_ASM_TRAP_H

#define TF_X(n)     ((n) * 8)
#define TF_SP       (31 * 8)
#define TF_PC       (32 * 8)
#define TF_PSTATE   (33 * 8)
#define TF_ORIG_X0  (34 * 8)
#define TF_VECTOR   (35 * 8)
#define TF_ESR      (36 * 8)
#define TF_FAR      (37 * 8)
#define TF_SIZE     (38 * 8)

/* vector: what entry.S came for */
#define VEC_SYNC        0
#define VEC_IRQ         1
#define VEC_FIQ         2
#define VEC_SERROR      3
#define SYSCALL_VECTOR  0x100

#ifndef __ASSEMBLER__
#include <stdint.h>
#include "asm/layout.h"

struct trapframe {
    uint64_t x[31];
    uint64_t sp, pc, pstate;
    uint64_t orig_x0;                   /* a system call's first argument (x0 becomes the result) */
    uint64_t vector, esr, far;
};
_Static_assert(sizeof(struct trapframe) == TF_SIZE && TF_SIZE % 16 == 0, "trapframe");
_Static_assert(__builtin_offsetof(struct trapframe, far) == TF_FAR, "trapframe");

#define PSR_MODE_MASK 0x1F              /* 0: EL0, AArch64 */
#define PSR_SS        (1UL << 21)       /* a single step pending */
#define PSR_USER      0xF1200000UL      /* what a program may set: NZCV, DIT, SS */
static inline int tf_user(const struct trapframe *tf) { return (tf->pstate & 0xF) == 0; }

/* A system call, Linux's arm64 convention: the number in w8, the arguments
   in x0..x5, the result in x0; the frame's pc is past the SVC. */
static inline uint64_t tf_nr(const struct trapframe *tf) { return (uint32_t)tf->x[8]; }
static inline uint64_t tf_arg(const struct trapframe *tf, int i) { return i == 0 ? tf->orig_x0 : tf->x[i]; }
static inline void tf_set_nr(struct trapframe *tf, uint64_t v) { tf->x[8] = v; }  /* (at a call's entry) */
static inline uint64_t tf_pc(const struct trapframe *tf) { return tf->pc; }
static inline uint64_t tf_ret(const struct trapframe *tf) { return tf->x[0]; }
static inline void tf_set_ret(struct trapframe *tf, uint64_t v) { tf->x[0] = v; }
static inline int tf_in_syscall(const struct trapframe *tf) { return tf->vector == SYSCALL_VECTOR; }
/* the interrupted call runs again when the frame is resumed */
static inline void tf_syscall_again(struct trapframe *tf, long nr)
{
    tf->x[8] = (uint64_t)nr;
    tf->x[0] = tf->orig_x0;
    tf->pc -= 4;
}
static inline uint64_t tf_sp(const struct trapframe *tf) { return tf->sp; }
static inline void tf_set_sp(struct trapframe *tf, uint64_t v) { tf->sp = v; }
/* a zeroed frame made to enter a new program at entry with stack sp */
static inline void tf_start_user(struct trapframe *tf, uint64_t entry, uint64_t sp)
{
    tf->pc = entry;
    tf->sp = sp;
    tf->pstate = 0;                     /* EL0, nothing masked */
}
static inline int tf_pc_ok(const struct trapframe *tf) { (void)tf; return 1; }   /* (any pc faults in the program) */
static inline void tf_no_step(struct trapframe *tf) { tf->pstate &= ~PSR_SS; }

#define USER_RED_ZONE 0                 /* the ABI has none */
#define ARCH_SIGRETURN_TRAMPOLINE 1     /* a handler without sa_restorer returns to the vDSO's (signal.c) */

/* (the stack an entry from user mode lands on is where the last exit left
   SP: past the frame, the top of the process's kernel stack) */
static inline void cpu_set_kernel_stack(uint64_t top) { (void)top; }
void cpu_init(void);                    /* this CPU's PAN and the like (cpu.c) */
void trap(struct trapframe *tf);
long syscall_dispatch(struct trapframe *tf);
long arch_dispatch(struct trapframe *tf);       /* the calls only this arch has; -ENOSYS: none */
void user_return(struct trapframe *tf);  /* last stop before user mode */

/* entry.S: kernel context switch */
void swtch(uint64_t *save, uint64_t load);
extern char fork_trampoline[];
#endif

#endif

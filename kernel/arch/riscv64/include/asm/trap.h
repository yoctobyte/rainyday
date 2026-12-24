/* Rainyday riscv64: the register frame every entry into the kernel builds
   (entry.S, at these offsets: TF_*). Its first 32 words are Linux's
   struct user_regs_struct: the pc in x0's place. */
#ifndef RAINYDAY_ASM_TRAP_H
#define RAINYDAY_ASM_TRAP_H

/* a register: 8 bytes, or 4 on riscv32, which is built from these files too */
#define REGBYTES    (__riscv_xlen / 8)
#define TF_X(n)     ((n) * REGBYTES)
#define TF_PC       0
#define TF_STATUS   (32 * REGBYTES)
#define TF_ORIG_A0  (33 * REGBYTES)
#define TF_VECTOR   (34 * REGBYTES)
#define TF_ADDR     (35 * REGBYTES)
#define TF_SIZE     (36 * REGBYTES)
#ifdef __ASSEMBLER__
#if __riscv_xlen == 64
#define REG_L       ld
#define REG_S       sd
#define REG_SC      sc.d
#else
#define REG_L       lw
#define REG_S       sw
#define REG_SC      sc.w
#endif
#endif

/* vector: scause: an exception's code, or an interrupt's from 0x40 */
#define EXC_FETCH_ALIGN  0
#define EXC_FETCH_ACCESS 1
#define EXC_ILLEGAL      2
#define EXC_BREAK        3
#define EXC_LOAD_ALIGN   4
#define EXC_LOAD_ACCESS  5
#define EXC_STORE_ALIGN  6
#define EXC_STORE_ACCESS 7
#define EXC_ECALL        8
#define EXC_FETCH_PAGE   12
#define EXC_LOAD_PAGE    13
#define EXC_STORE_PAGE   15
#define VEC_IRQ          0x40
#define IRQ_SOFT         1
#define IRQ_TIMER        5
#define IRQ_EXTERNAL     9
#define SYSCALL_VECTOR   0x100

/* sstatus */
#define SR_SIE      (1 << 1)
#define SR_SPIE     (1 << 5)
#define SR_SPP      (1 << 8)            /* it came from the kernel */
#define SR_VS       (3 << 9)            /* vectors: off, or what the program did (3: written) */
#define SR_VS_CLEAN (2 << 9)
#define SR_FS       (3 << 13)           /* floating point on (always "dirty": saved at each switch) */
#define SR_SUM      (1 << 18)           /* the kernel may touch programs' pages (uaccess.S alone) */

#ifndef __ASSEMBLER__
#include <stdint.h>
#include "asm/layout.h"

typedef unsigned long reg_t;

struct trapframe {
    reg_t x[32];                        /* x[0]: the pc */
    reg_t status;
    reg_t orig_a0;                      /* a system call's first argument (a0 becomes the result) */
    reg_t vector, addr;                 /* addr: stval */
};
_Static_assert(sizeof(struct trapframe) == TF_SIZE && TF_SIZE % 16 == 0, "trapframe");
_Static_assert(__builtin_offsetof(struct trapframe, addr) == TF_ADDR, "trapframe");

#if __riscv_xlen == 64
#define SR_USER (SR_SPIE | SR_FS | 2UL << 32)   /* a program's: 64-bit (UXL), interrupts, floating point */
#else
#define SR_USER (SR_SPIE | SR_FS)
#endif
struct proc;
int vector_first_use(struct proc *p, struct trapframe *tf);     /* an illegal instruction: 1 if it was that */
static inline int tf_user(const struct trapframe *tf) { return !(tf->status & SR_SPP); }

/* A system call, Linux's riscv convention: the number in a7, the arguments
   in a0..a5, the result in a0; the frame's pc is past the ECALL. */
static inline uint64_t tf_nr(const struct trapframe *tf) { return (uint32_t)tf->x[17]; }
static inline uint64_t tf_arg(const struct trapframe *tf, int i) { return i == 0 ? tf->orig_a0 : tf->x[10 + i]; }
static inline void tf_set_nr(struct trapframe *tf, uint64_t v) { tf->x[17] = (reg_t)v; }  /* (at a call's entry) */
static inline uint64_t tf_pc(const struct trapframe *tf) { return tf->x[0]; }
static inline uint64_t tf_ret(const struct trapframe *tf) { return (uint64_t)(int64_t)(long)tf->x[10]; }
static inline void tf_set_ret(struct trapframe *tf, uint64_t v) { tf->x[10] = (reg_t)v; }
static inline int tf_in_syscall(const struct trapframe *tf) { return tf->vector == SYSCALL_VECTOR; }
/* the interrupted call runs again when the frame is resumed */
static inline void tf_syscall_again(struct trapframe *tf, long nr)
{
    tf->x[17] = (reg_t)nr;
    tf->x[10] = tf->orig_a0;
    tf->x[0] -= 4;
}
static inline uint64_t tf_sp(const struct trapframe *tf) { return tf->x[2]; }
static inline void tf_set_sp(struct trapframe *tf, uint64_t v) { tf->x[2] = (reg_t)v; }
/* a zeroed frame made to enter a new program at entry with stack sp */
static inline void tf_start_user(struct trapframe *tf, uint64_t entry, uint64_t sp)
{
    tf->x[0] = (reg_t)entry;
    tf->x[2] = (reg_t)sp;
    tf->status = SR_USER;
}
static inline int tf_pc_ok(const struct trapframe *tf) { (void)tf; return 1; }   /* (any pc faults in the program) */
static inline void tf_no_step(struct trapframe *tf) { (void)tf; }       /* (there is no single step) */

#define USER_RED_ZONE 0                 /* the ABI has none */
#define ARCH_SIGRETURN_TRAMPOLINE 1     /* a handler returns to the vDSO's (signal.c) */

/* (entry.S notes the stack at each exit to a program: where the frame ended) */
static inline void cpu_set_kernel_stack(uint64_t top) { (void)top; }
void cpu_init(void);                    /* this CPU's control registers (cpu.c) */
void trap(struct trapframe *tf);
long syscall_dispatch(struct trapframe *tf);
long arch_dispatch(struct trapframe *tf);       /* the calls only this arch has; -ENOSYS: none */
void user_return(struct trapframe *tf);  /* last stop before user mode */

/* entry.S: kernel context switch */
void swtch(uint64_t *save, uint64_t load);
extern char fork_trampoline[];
#endif

#endif

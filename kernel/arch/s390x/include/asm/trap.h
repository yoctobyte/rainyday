/* Rainyday s390x: the register frame every entry into the kernel builds
   (entry.S, at these offsets: TF_*). It begins as Linux's s390_regs, what a
   debugger gets. */
#ifndef RAINYDAY_ASM_TRAP_H
#define RAINYDAY_ASM_TRAP_H

#define TF_MASK     0
#define TF_PC       8
#define TF_X(n)     (16 + (n) * 8)
#define TF_ACRS     144
#define TF_ORIG_R2  208
#define TF_VECTOR   216
#define TF_CODE     224
#define TF_ILC      228
#define TF_TEID     232
#define TF_PARAM    240
#define TF_SIZE     256
#define FRAME       160                 /* what a function's caller leaves for its registers */

/* vector: a program interruption's code (below 0x100), or: */
#define VEC_EXT         0x100
#define VEC_IO          0x101
#define SYSCALL_VECTOR  0x102

#define PGM_OPERATION   0x01
#define PGM_PRIVILEGED  0x02
#define PGM_PROTECTION  0x04
#define PGM_ADDRESSING  0x05
#define PGM_SPEC        0x06
#define PGM_DATA        0x07
#define PGM_OVERFLOW    0x08
#define PGM_DIVIDE      0x09
#define PGM_SEGMENT     0x10
#define PGM_PAGE        0x11
#define PGM_TRANS_SPEC  0x12
#define PGM_VECTOR      0x1B
#define PGM_ASCE        0x38
#define PGM_REGION1     0x39
#define PGM_REGION3     0x3B
#define PGM_PER         0x80            /* an event of the debugger's; beside another code, or alone */

/* the PSW's mask */
#define PSW_PER     0x4000000000000000
#define PSW_DAT     0x0400000000000000
#define PSW_IO      0x0200000000000000
#define PSW_EXT     0x0100000000000000
#define PSW_MCHECK  0x0004000000000000
#define PSW_WAIT    0x0002000000000000
#define PSW_PROBLEM 0x0001000000000000
#define PSW_HOME    0x0000C00000000000
#define PSW_CC      0x0000300000000000  /* the condition code, and below it the program's mask */
#define PSW_PM      0x00000F0000000000
#define PSW_64      0x0000000180000000
#define PSW_KERNEL  0x0400C00180000000
#define PSW_USER    0x0705000180000000

#include "asm/layout.h"

#ifndef __ASSEMBLER__
#include <stdint.h>
#include "asm/layout.h"

struct trapframe {
    uint64_t mask, pc;
    uint64_t x[16];
    uint32_t acrs[16];                  /* a0, a1: a program's TLS pointer, the kernel's stack guard */
    uint64_t orig_r2;                   /* a system call's first argument (r2 becomes the result) */
    uint64_t vector;
    uint32_t code;                      /* an SVC's number, an external interruption's code, a subchannel */
    uint32_t ilc;                       /* the instruction's length */
    uint64_t teid;                      /* a translation's or protection's: the page, the space, the way */
    uint64_t param;
    uint64_t pad;
};
_Static_assert(sizeof(struct trapframe) == TF_SIZE && __builtin_offsetof(struct trapframe, vector) == TF_VECTOR &&
               __builtin_offsetof(struct trapframe, param) == TF_PARAM, "trapframe");

static inline int tf_user(const struct trapframe *tf) { return (tf->mask & PSW_PROBLEM) != 0; }

/* A system call, Linux's convention: SVC's number, or r1's when that is 0
   (entry.S), the arguments in r2..r7, the result in r2 */
static inline uint64_t tf_nr(const struct trapframe *tf) { return tf->code; }
static inline uint64_t tf_arg(const struct trapframe *tf, int i) { return i == 0 ? tf->orig_r2 : tf->x[2 + i]; }
static inline void tf_set_nr(struct trapframe *tf, uint64_t v) { tf->code = (uint32_t)v; }
static inline uint64_t tf_pc(const struct trapframe *tf) { return tf->pc; }
static inline uint64_t tf_ret(const struct trapframe *tf) { return tf->x[2]; }
static inline void tf_set_ret(struct trapframe *tf, uint64_t v) { tf->x[2] = v; }
static inline int tf_in_syscall(const struct trapframe *tf) { return tf->vector == SYSCALL_VECTOR; }
/* the interrupted call runs again when the frame is resumed */
static inline void tf_syscall_again(struct trapframe *tf, long nr)
{
    (void)nr;                           /* (in the SVC, or r1 still) */
    tf->x[2] = tf->orig_r2;
    tf->pc -= tf->ilc;
}
static inline uint64_t tf_sp(const struct trapframe *tf) { return tf->x[15]; }
static inline void tf_set_sp(struct trapframe *tf, uint64_t v) { tf->x[15] = v; }
/* a zeroed frame made to enter a new program at entry with stack sp */
static inline void tf_start_user(struct trapframe *tf, uint64_t entry, uint64_t sp)
{
    tf->mask = PSW_USER;
    tf->pc = entry;
    tf->x[15] = sp;
}
static inline int tf_pc_ok(const struct trapframe *tf) { (void)tf; return 1; }   /* (any pc faults in the program; see trap()) */
static inline void tf_no_step(struct trapframe *tf) { tf->mask &= ~PSW_PER; }

#define USER_RED_ZONE 0                 /* (a function saves its registers above its stack pointer) */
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

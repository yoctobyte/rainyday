/* Rainyday mips: the register frame every entry into the kernel builds
   (entry.S, at these offsets: TF_*). */
#ifndef RAINYDAY_ASM_TRAP_H
#define RAINYDAY_ASM_TRAP_H

#define TF_X(n)     ((n) * 8)
#define TF_LO       (32 * 8)
#define TF_HI       (33 * 8)
#define TF_PC       (34 * 8)
#define TF_ADDR     (35 * 8)
#define TF_STATUS   (36 * 8)
#define TF_CAUSE    (37 * 8)
#define TF_VECTOR   (38 * 8)
#define TF_ORIG_V0  (39 * 8)
#define TF_ORIG_A3  (40 * 8)
#define TF_SIZE     (42 * 8)

/* vector: the exception's code (Cause.ExcCode); 0 an interrupt */
#define EXC_INT      0
#define EXC_MOD      1                  /* a store to a page that is read only */
#define EXC_TLBL     2                  /* no valid page: a load or a fetch */
#define EXC_TLBS     3                  /* a store */
#define EXC_ADEL     4                  /* misaligned, or not the program's */
#define EXC_ADES     5
#define EXC_IBE      6                  /* the bus said no */
#define EXC_DBE      7
#define EXC_SYSCALL  8
#define EXC_BREAK    9
#define EXC_NO_INSN  10
#define EXC_NO_CP    11
#define EXC_OVERFLOW 12
#define EXC_TRAP     13
#define EXC_FP       15
#define SYSCALL_VECTOR 0x100

#define STATUS_USER  0x10               /* Status.UM: it came from a program */

#ifndef __ASSEMBLER__
#include <stdint.h>
#include "asm/layout.h"

struct trapframe {
    uint64_t x[32];                     /* x[0]: 0 */
    uint64_t lo, hi;
    uint64_t pc, addr;                  /* EPC, BadVAddr */
    uint64_t status, cause;
    uint64_t vector;
    uint64_t orig_v0, orig_a3;          /* a system call's number, its fourth argument (both become results) */
    uint64_t pad;
};
_Static_assert(sizeof(struct trapframe) == TF_SIZE && TF_SIZE % 16 == 0, "trapframe");
_Static_assert(__builtin_offsetof(struct trapframe, orig_a3) == TF_ORIG_A3, "trapframe");

static inline int tf_user(const struct trapframe *tf) { return (tf->status & STATUS_USER) != 0; }

/* A system call, Linux's n64 convention: the number in v0, the arguments in
   a0..a5; the result in v0, with a3 = 0, or an error's number (positive) in
   v0 with a3 = 1. The numbers of errors are MIPS's own: abi.c. */
uint64_t arch_result(uint64_t v, uint64_t *failed);     /* the kernel's -errno, or a value */
static inline uint64_t tf_nr(const struct trapframe *tf) { return (uint32_t)tf->x[2]; }
static inline uint64_t tf_arg(const struct trapframe *tf, int i) { return i == 3 ? tf->orig_a3 : tf->x[4 + i]; }
static inline void tf_set_nr(struct trapframe *tf, uint64_t v) { tf->x[2] = v; }        /* (at a call's entry) */
static inline uint64_t tf_pc(const struct trapframe *tf) { return tf->pc; }
static inline uint64_t tf_ret(const struct trapframe *tf) { return tf->x[7] ? -tf->x[2] : tf->x[2]; }
static inline void tf_set_ret(struct trapframe *tf, uint64_t v) { tf->x[2] = arch_result(v, &tf->x[7]); }
static inline int tf_in_syscall(const struct trapframe *tf) { return tf->vector == SYSCALL_VECTOR; }
/* the interrupted call runs again when the frame is resumed */
static inline void tf_syscall_again(struct trapframe *tf, long nr)
{
    tf->x[2] = (uint64_t)nr;
    tf->x[7] = tf->orig_a3;
    tf->pc -= 4;
}
static inline uint64_t tf_sp(const struct trapframe *tf) { return tf->x[29]; }
static inline void tf_set_sp(struct trapframe *tf, uint64_t v) { tf->x[29] = v; }
void tf_start_user(struct trapframe *tf, uint64_t entry, uint64_t sp);  /* a zeroed frame made to enter a new program */
static inline int tf_pc_ok(const struct trapframe *tf) { (void)tf; return 1; }  /* (any pc faults in the program) */
static inline void tf_no_step(struct trapframe *tf) { (void)tf; }

#define USER_RED_ZONE 0
#define ARCH_SIGRETURN_TRAMPOLINE 1     /* a handler returns to the vDSO's (signal.c) */

static inline void cpu_set_kernel_stack(uint64_t top) { (void)top; }    /* (entry.S notes it at each exit) */
void cpu_init(void);                    /* this CPU's control registers (cpu.c) */
void trap(struct trapframe *tf);
long syscall_dispatch(struct trapframe *tf);
long arch_dispatch(struct trapframe *tf);       /* the calls only this arch has; -ENOSYS: none */
void user_return(struct trapframe *tf); /* last stop before user mode */

/* entry.S: kernel context switch */
void swtch(uint64_t *save, uint64_t load);
extern char fork_trampoline[];
#endif

#endif

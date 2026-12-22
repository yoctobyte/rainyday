/* Rainyday ppc64le: the register frame every entry into the kernel builds
   (entry.S, at these offsets: TF_*). It begins as Linux's struct
   user_pt_regs. */
#ifndef RAINYDAY_ASM_TRAP_H
#define RAINYDAY_ASM_TRAP_H

#define TF_X(n)     ((n) * 8)
#define TF_PC       (32 * 8)
#define TF_MSR      (33 * 8)
#define TF_ORIG_R3  (34 * 8)
#define TF_CTR      (35 * 8)
#define TF_LR       (36 * 8)
#define TF_XER      (37 * 8)
#define TF_CR       (38 * 8)
#define TF_SOFTE    (39 * 8)
#define TF_TRAP     (40 * 8)
#define TF_DAR      (41 * 8)
#define TF_DSISR    (42 * 8)
#define TF_RESULT   (43 * 8)
#define TF_VECTOR   (44 * 8)
#define TF_AMR      (45 * 8)
#define TF_SIZE     (46 * 8)
#define TF_HEAD     32                  /* below a frame: the ABI's stack header, for the C called */

/* vector: the interrupt's address */
#define EXC_DATA     0x300
#define EXC_DATA_SEG 0x380              /* an address outside the tables' reach */
#define EXC_FETCH    0x400
#define EXC_FETCH_SEG 0x480
#define EXC_EXTERNAL 0x500
#define EXC_ALIGN    0x600
#define EXC_PROGRAM  0x700
#define EXC_DEC      0x900
#define EXC_DOORBELL 0xA00
#define EXC_TRACE    0xD00
#define EXC_FACILITY 0xF60
#define SYSCALL_VECTOR 0xC00
#define VEC_NONE     0x1000             /* a frame that is not a system call's return any more */

#define MSR_LE  0x1
#define MSR_RI  0x2
#define MSR_DR  0x10
#define MSR_IR  0x20
#define MSR_SE  0x400                   /* a trace interrupt after each instruction */
#define MSR_ME  0x1000
#define MSR_FP  0x2000
#define MSR_PR  0x4000                  /* it came from a program */
#define MSR_EE  0x8000
#define MSR_VSX 0x800000
#define MSR_VEC 0x2000000
#define MSR_SF  0x8000000000000000
#define MSR_KERNEL 0x8000000000001033   /* SF ME IR DR RI LE */
#define MSR_USER   0x800000000280F033   /* and VEC VSX EE PR FP */

#define DSISR_STORE 0x02000000

#ifndef __ASSEMBLER__
#include <stdint.h>
#include "asm/layout.h"

struct trapframe {
    uint64_t x[32];
    uint64_t pc, msr, orig_r3;          /* (a call's first argument: r3 becomes the result) */
    uint64_t ctr, lr, xer, cr, softe, trap, dar, dsisr, result;
    uint64_t vector, amr;
};
_Static_assert(sizeof(struct trapframe) == TF_SIZE && TF_SIZE % 16 == 0, "trapframe");
_Static_assert(__builtin_offsetof(struct trapframe, vector) == TF_VECTOR, "trapframe");

static inline int tf_user(const struct trapframe *tf) { return (tf->msr & MSR_PR) != 0; }

/* A system call, Linux's powerpc convention: the number in r0, the arguments
   in r3..r8, the result in r3. An error is told by CR0's SO bit and a
   positive number: made so at the last moment (syscall_result, signal.c);
   till then the frame has the negative one, as everywhere. */
static inline uint64_t tf_nr(const struct trapframe *tf) { return (uint32_t)tf->x[0]; }
static inline uint64_t tf_arg(const struct trapframe *tf, int i) { return i == 0 ? tf->orig_r3 : tf->x[3 + i]; }
static inline void tf_set_nr(struct trapframe *tf, uint64_t v) { tf->x[0] = v; }  /* (at a call's entry) */
static inline uint64_t tf_pc(const struct trapframe *tf) { return tf->pc; }
static inline uint64_t tf_ret(const struct trapframe *tf) { return tf->x[3]; }
static inline void tf_set_ret(struct trapframe *tf, uint64_t v) { tf->x[3] = v; }
static inline int tf_in_syscall(const struct trapframe *tf) { return tf->vector == SYSCALL_VECTOR; }
/* the interrupted call runs again when the frame is resumed */
static inline void tf_syscall_again(struct trapframe *tf, long nr)
{
    tf->x[0] = (uint64_t)nr;
    tf->x[3] = tf->orig_r3;
    tf->pc -= 4;
    tf->vector = VEC_NONE;
}
static inline uint64_t tf_sp(const struct trapframe *tf) { return tf->x[1]; }
static inline void tf_set_sp(struct trapframe *tf, uint64_t v) { tf->x[1] = v; }
/* a zeroed frame made to enter a new program at entry with stack sp */
static inline void tf_start_user(struct trapframe *tf, uint64_t entry, uint64_t sp)
{
    tf->pc = entry;
    tf->x[1] = sp;
    tf->x[12] = entry;                  /* (ELFv2: a function's address at its entry) */
    tf->msr = MSR_USER;
    tf->softe = 1;
}
static inline int tf_pc_ok(const struct trapframe *tf) { (void)tf; return 1; }   /* (any pc faults in the program) */
static inline void tf_no_step(struct trapframe *tf) { tf->msr &= ~(uint64_t)MSR_SE; }

#define USER_RED_ZONE 512               /* (288 by the ABI; Linux leaves so much) */
#define ARCH_SIGRETURN_TRAMPOLINE 1     /* a handler returns to the vDSO's (signal.c) */

/* (entry.S notes the stack at each exit to a program: where the frame ended) */
static inline void cpu_set_kernel_stack(uint64_t top) { (void)top; }
void cpu_init(void);                    /* this CPU's control registers (cpu.c) */
void trap(struct trapframe *tf);
void syscall_result(struct trapframe *tf);
long syscall_dispatch(struct trapframe *tf);
long arch_dispatch(struct trapframe *tf);       /* the calls only this arch has; -ENOSYS: none */
void user_return(struct trapframe *tf);  /* last stop before user mode */

/* entry.S: kernel context switch */
void swtch(uint64_t *save, uint64_t load);
extern char fork_trampoline[];
#endif

#endif

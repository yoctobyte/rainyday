/* Rainyday loongarch64: the register frame every entry into the kernel builds
   (entry.S, at these offsets: TF_*). It begins as Linux's struct
   user_pt_regs. */
#ifndef RAINYDAY_ASM_TRAP_H
#define RAINYDAY_ASM_TRAP_H

#define TF_X(n)     ((n) * 8)
#define TF_ORIG_A0  (32 * 8)
#define TF_PC       (33 * 8)
#define TF_ADDR     (34 * 8)
#define TF_STATUS   (35 * 8)
#define TF_VECTOR   (36 * 8)
#define TF_IRQS     (37 * 8)
#define TF_SIZE     (38 * 8)

/* vector: the exception's code (ESTAT.Ecode); an interrupt's is 0, made VEC_IRQ */
#define EXC_LOAD_INV     1              /* no valid page */
#define EXC_STORE_INV    2
#define EXC_FETCH_INV    3
#define EXC_MODIFY       4              /* a store to a page that is read only */
#define EXC_NO_READ      5
#define EXC_NO_EXEC      6
#define EXC_PRIVILEGE    7
#define EXC_ADDRESS      8
#define EXC_ALIGN        9
#define EXC_BOUNDS       10
#define EXC_SYSCALL      11
#define EXC_BREAK        12
#define EXC_NO_INSN      13
#define EXC_PRIV_INSN    14
#define EXC_FP_OFF       15
#define EXC_LSX_OFF      16
#define EXC_LASX_OFF     17
#define EXC_FP           18
#define VEC_IRQ          0x40
#define SYSCALL_VECTOR   0x100

/* ESTAT and ECFG: interrupt lines */
#define IRQ_EXTERNAL     3              /* (the extended controller's, as eiointc.c routes it) */
#define IRQ_TIMER        11
#define IRQ_IPI          12

/* PRMD */
#define PRMD_USER   3                   /* it came from a program */
#define PRMD_PIE    4                   /* interrupts were on */

#ifndef __ASSEMBLER__
#include <stdint.h>
#include "asm/layout.h"

struct trapframe {
    uint64_t x[32];                     /* x[0]: 0 */
    uint64_t orig_a0;                   /* a system call's first argument (a0 becomes the result) */
    uint64_t pc, addr;                  /* ERA, BADV */
    uint64_t status;                    /* PRMD */
    uint64_t vector, irqs;              /* irqs: the lines pending */
};
_Static_assert(sizeof(struct trapframe) == TF_SIZE && TF_SIZE % 16 == 0, "trapframe");
_Static_assert(__builtin_offsetof(struct trapframe, vector) == TF_VECTOR, "trapframe");

struct proc;
int vector_first_use(struct proc *p, uint64_t vector);  /* LSX or LASX found off: 1 if now on */
static inline int tf_user(const struct trapframe *tf) { return (tf->status & 3) == PRMD_USER; }

/* A system call, Linux's loongarch convention: the number in a7, the
   arguments in a0..a5, the result in a0; the frame's pc is past the SYSCALL. */
static inline uint64_t tf_nr(const struct trapframe *tf) { return (uint32_t)tf->x[11]; }
static inline uint64_t tf_arg(const struct trapframe *tf, int i) { return i == 0 ? tf->orig_a0 : tf->x[4 + i]; }
static inline void tf_set_nr(struct trapframe *tf, uint64_t v) { tf->x[11] = v; }  /* (at a call's entry) */
static inline uint64_t tf_pc(const struct trapframe *tf) { return tf->pc; }
static inline uint64_t tf_ret(const struct trapframe *tf) { return tf->x[4]; }
static inline void tf_set_ret(struct trapframe *tf, uint64_t v) { tf->x[4] = v; }
static inline int tf_in_syscall(const struct trapframe *tf) { return tf->vector == SYSCALL_VECTOR; }
/* the interrupted call runs again when the frame is resumed */
static inline void tf_syscall_again(struct trapframe *tf, long nr)
{
    tf->x[11] = (uint64_t)nr;
    tf->x[4] = tf->orig_a0;
    tf->pc -= 4;
}
static inline uint64_t tf_sp(const struct trapframe *tf) { return tf->x[3]; }
static inline void tf_set_sp(struct trapframe *tf, uint64_t v) { tf->x[3] = v; }
/* a zeroed frame made to enter a new program at entry with stack sp */
static inline void tf_start_user(struct trapframe *tf, uint64_t entry, uint64_t sp)
{
    tf->pc = entry;
    tf->x[3] = sp;
    tf->status = PRMD_USER | PRMD_PIE;
}
static inline int tf_pc_ok(const struct trapframe *tf) { (void)tf; return 1; }   /* (any pc faults in the program) */
static inline void tf_no_step(struct trapframe *tf) { (void)tf; }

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

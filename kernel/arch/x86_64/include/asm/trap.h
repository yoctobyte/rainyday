/* Rainyday x86-64: the register frame every entry into the kernel builds.
   entry.S pushes it in exactly this order (lowest address first). */
#ifndef RAINYDAY_ASM_TRAP_H
#define RAINYDAY_ASM_TRAP_H

#include <stdint.h>
#include "asm/layout.h"

struct trapframe {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector, error;          /* vector SYSCALL_VECTOR for a syscall */
    uint64_t rip, cs, rflags, rsp, ss;   /* the hardware's iretq frame */
};

#define SYSCALL_VECTOR 0x100

/* The portable code reads and writes a frame through these. A system
   call, Linux's x86-64 convention: the number and the result in rax, the
   arguments in rdi rsi rdx r10 r8 r9; the syscall instruction is 2 bytes. */
static inline uint64_t tf_nr(const struct trapframe *tf) { return tf->rax; }
static inline uint64_t tf_arg(const struct trapframe *tf, int i)
{
    switch (i) {
    case 0: return tf->rdi;
    case 1: return tf->rsi;
    case 2: return tf->rdx;
    case 3: return tf->r10;
    case 4: return tf->r8;
    default: return tf->r9;
    }
}
static inline void tf_set_nr(struct trapframe *tf, uint64_t v) { tf->rax = v; }  /* (at a call's entry) */
static inline uint64_t tf_pc(const struct trapframe *tf) { return tf->rip; }
static inline uint64_t tf_ret(const struct trapframe *tf) { return tf->rax; }
static inline void tf_set_ret(struct trapframe *tf, uint64_t v) { tf->rax = v; }
static inline int tf_in_syscall(const struct trapframe *tf) { return tf->vector == SYSCALL_VECTOR; }
/* the interrupted call runs again when the frame is resumed */
static inline void tf_syscall_again(struct trapframe *tf, long nr)
{
    tf->rax = (uint64_t)nr;
    tf->rip -= 2;
}
static inline uint64_t tf_sp(const struct trapframe *tf) { return tf->rsp; }
static inline void tf_set_sp(struct trapframe *tf, uint64_t v) { tf->rsp = v; }
/* a zeroed frame made to enter a new program at entry with stack sp */
static inline void tf_start_user(struct trapframe *tf, uint64_t entry, uint64_t sp)
{
    tf->rip = entry;
    tf->cs = USER_CS;
    tf->rflags = 0x202;                 /* IF */
    tf->rsp = sp;
    tf->ss = USER_DS;
}
/* may a return to user mode go to the frame's rip? (iretq to a
   non-canonical one faults in the kernel: below USER_TOP is canonical) */
static inline int tf_pc_ok(const struct trapframe *tf) { return tf->rip < USER_TOP; }
/* no single step (a parent's is not its child's) */
static inline void tf_no_step(struct trapframe *tf) { tf->rflags &= ~(uint64_t)0x100; }

#define USER_RED_ZONE 128               /* below the stack pointer, the program's own */

void cpu_init(void);
void cpu_init_ap(int cpu);      /* another CPU: its TSS and syscall entry */
void cpu_resume(void);          /* the boot CPU after S3: GDT, TSS, IDT, syscall MSRs */
void cpu_protect(void);         /* SMEP and SMAP on, where the CPU has them (ticket 0030) */
int cpu_protect_param(const char *w);   /* nosmep, nosmap: 1 */
void cpu_set_kernel_stack(uint64_t top);
void trap(struct trapframe *tf);
long syscall_dispatch(struct trapframe *tf);
long arch_dispatch(struct trapframe *tf);       /* the calls only this arch has; -ENOSYS: none */
long arch_dispatch_args(struct trapframe *tf, uint64_t nr, const uint64_t a[6]);   /* the same, by number (0202) */
void user_return(struct trapframe *tf);  /* last stop before user mode */

/* entry.S: kernel context switch */
void swtch(uint64_t *save, uint64_t load);
extern char fork_trampoline[];

/* entry.S: leave the kernel through tf (iretq), never returns */
void trap_return(struct trapframe *tf) __attribute__((noreturn));

#endif

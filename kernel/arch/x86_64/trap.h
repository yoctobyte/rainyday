/* Gibux x86-64: the register frame every entry into the kernel builds.
   entry.S pushes it in exactly this order (lowest address first). */
#ifndef GIBUX_ARCH_X86_64_TRAP_H
#define GIBUX_ARCH_X86_64_TRAP_H

#include <stdint.h>

struct trapframe {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector, error;          /* vector SYSCALL_VECTOR for a syscall */
    uint64_t rip, cs, rflags, rsp, ss;   /* the hardware's iretq frame */
};

#define SYSCALL_VECTOR 0x100

void cpu_init(void);
void cpu_init_ap(int cpu);      /* another CPU: its TSS and syscall entry */
void cpu_set_kernel_stack(uint64_t top);
void trap(struct trapframe *tf);
long syscall_dispatch(struct trapframe *tf);
void user_return(struct trapframe *tf);  /* last stop before user mode */

/* entry.S: kernel context switch */
void swtch(uint64_t *save, uint64_t load);
extern char fork_trampoline[];

/* entry.S: leave the kernel through tf (iretq), never returns */
void trap_return(struct trapframe *tf) __attribute__((noreturn));

#endif

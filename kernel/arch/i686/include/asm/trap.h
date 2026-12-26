/* Rainyday i686: the register frame every entry into the kernel builds.
   entry.S pushes it in exactly this order (lowest address first); the
   registers in the order of ptrace's user_regs_struct. */
#ifndef RAINYDAY_ASM_TRAP_H
#define RAINYDAY_ASM_TRAP_H

#include <stdint.h>
#include "asm/layout.h"

struct trapframe {
    uint32_t ebx, ecx, edx, esi, edi, ebp, eax;
    uint32_t ds, es, fs, gs;
    uint32_t vector, error;             /* vector SYSCALL_VECTOR for a system call */
    uint32_t eip, cs, eflags;           /* the hardware's iret frame */
    uint32_t esp, ss;                   /* (only there when it came from user mode) */
};

#define SYSCALL_VECTOR 0x100
static inline int tf_user(const struct trapframe *tf) { return (tf->cs & 3) != 0; }

/* A system call, Linux's i386 convention: int 0x80 (2 bytes), the number
   and the result in eax, the arguments in ebx ecx edx esi edi ebp. */
static inline uint64_t tf_nr(const struct trapframe *tf) { return tf->eax; }
static inline uint64_t tf_arg(const struct trapframe *tf, int i) { return (&tf->ebx)[i]; }
static inline void tf_set_nr(struct trapframe *tf, uint64_t v) { tf->eax = (uint32_t)v; }  /* (at a call's entry) */
static inline uint64_t tf_pc(const struct trapframe *tf) { return tf->eip; }
static inline uint64_t tf_ret(const struct trapframe *tf) { return (uint64_t)(int64_t)(int32_t)tf->eax; }
static inline void tf_set_ret(struct trapframe *tf, uint64_t v) { tf->eax = (uint32_t)v; }
static inline int tf_in_syscall(const struct trapframe *tf) { return tf->vector == SYSCALL_VECTOR; }
/* the interrupted call runs again when the frame is resumed */
static inline void tf_syscall_again(struct trapframe *tf, long nr)
{
    tf->eax = (uint32_t)nr;
    tf->eip -= 2;
}
static inline uint64_t tf_sp(const struct trapframe *tf) { return tf->esp; }
static inline void tf_set_sp(struct trapframe *tf, uint64_t v) { tf->esp = (uint32_t)v; }
/* a zeroed frame made to enter a new program at entry with stack sp */
static inline void tf_start_user(struct trapframe *tf, uint64_t entry, uint64_t sp)
{
    tf->eip = (uint32_t)entry;
    tf->cs = USER_CS;
    tf->eflags = 0x202;                 /* IF */
    tf->esp = (uint32_t)sp;
    tf->ss = tf->ds = tf->es = USER_DS;
}
static inline int tf_pc_ok(const struct trapframe *tf) { (void)tf; return 1; }   /* (any eip faults in the program) */
/* no single step (a parent's is not its child's) */
static inline void tf_no_step(struct trapframe *tf) { tf->eflags &= ~0x100u; }

#define USER_RED_ZONE 0                 /* the ABI has none */

void cpu_init(void);
void cpu_init_ap(int cpu);      /* another CPU: its GDT, TSS and IDT */
void cpu_resume(void);          /* the boot CPU after a sleep: the same, but SMEP and SMAP */
void cpu_protect(void);         /* SMEP and SMAP on, where the CPU has them (ticket 0030) */
int cpu_protect_param(const char *w);   /* nosmep, nosmap: 1 */
void cpu_set_kernel_stack(uint64_t top);
void cpu_load_tls(const uint64_t *d);   /* the running thread's three descriptors */
void trap(struct trapframe *tf);
long syscall_dispatch(struct trapframe *tf);
long arch_dispatch(struct trapframe *tf);       /* the calls only this arch has; -ENOSYS: none */
void user_return(struct trapframe *tf);  /* last stop before user mode */

/* entry.S: kernel context switch */
void swtch(uint64_t *save, uint64_t load);
extern char fork_trampoline[];

#endif

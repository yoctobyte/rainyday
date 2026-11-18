/* Rainyday Xtensa: a thread's state besides its registers (THREADPTR, the
   TLS pointer), the kernel stack a program's traps land on, and a new
   thread's first context (entry.S's swtch and fork_trampoline). */
#include <stdint.h>
#include "asm/thread.h"
#include "asm/trap.h"
#include "asm/trapframe.h"
#include "../../proc.h"
#include "../../errno.h"

void trap_return(struct trapframe *tf) __attribute__((noreturn));      /* entry.S */
void fork_return(struct trapframe *tf);

uint64_t arch_thread_extra(void)
{
    return 0;
}

void arch_thread_init(struct proc *p, uint8_t *block)
{
    (void)block;
    p->arch.threadptr = 0;
}

static void set_threadptr(uint32_t v)
{
    __asm__ volatile ("wur.threadptr %0" : : "a"(v));
}

static uint32_t get_threadptr(void)
{
    uint32_t v;
    __asm__ volatile ("rur.threadptr %0" : "=a"(v));
    return v;
}

void arch_switch_in(struct proc *p)
{
    set_threadptr(p->arch.threadptr);
}

void arch_switch_out(struct proc *p)
{
    p->arch.threadptr = get_threadptr();
}

void arch_thread_fork(struct proc *c, struct proc *p, int settls, uint64_t tls)
{
    (void)p;
    c->arch.threadptr = settls ? (uint32_t)tls : get_threadptr();
}

void arch_thread_exec(struct proc *p)
{
    p->arch.threadptr = 0;
    set_threadptr(0);
}

void arch_thread_sync(struct proc *p)
{
    p->arch.threadptr = get_threadptr();
}

/* the top of the running thread's kernel stack: a trap from its program
   builds its frame there (vectors.S, user_entry) */
uint32_t xtensa_kernel_stack;

void cpu_set_kernel_stack(uint64_t top)
{
    xtensa_kernel_stack = (uint32_t)top;
}

/* A program starts with window overflows on, interrupts on, the user
   vector, and only its own (empty) frame: what rfe gives it. */
void tf_start_user(struct trapframe *tf, uint64_t entry, uint64_t sp)
{
    tf->pc = (uint32_t)entry;
    tf->ps = PS_UM | PS_WOE | PS_EXCM | PS_CALLINC(1);
    tf->a[1] = (uint32_t)sp;
}

/* swtch's first return lands in fork_trampoline as if from a call4: below
   ctx the save area holds its window's a0..a3 (a1: a stack under the
   frame, a2: the frame); at ctx, swtch's return address and PS. */
uint64_t arch_initial_ctx(struct trapframe *tf)
{
    uint32_t tsp = ((uint32_t)(unsigned long)tf - 16) & ~15u;
    uint32_t *ctx = (uint32_t *)(unsigned long)(tsp - 64);
    ctx[-4] = 0;                                    /* a0: nowhere to return to */
    ctx[-3] = tsp;                                  /* a1 */
    ctx[-2] = (uint32_t)(unsigned long)tf;          /* a2 */
    ctx[-1] = 0;
    ctx[0] = ((uint32_t)(unsigned long)fork_trampoline & 0x3FFFFFFFu) | (1u << 30);   /* call4 */
    ctx[1] = PS_WOE | PS_INTLEVEL_KERNEL;
    return (uint64_t)(unsigned long)ctx;
}

void fork_return(struct trapframe *tf)
{
    user_return(tf);
    trap_return(tf);
}

long arch_dispatch(struct trapframe *tf)
{
    (void)tf;
    return -ENOSYS;
}

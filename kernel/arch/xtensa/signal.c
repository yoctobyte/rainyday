/* Gibux Xtensa: a signal handler's frame. Linux's Xtensa layout comes
   with programs (ticket 0014, stage 3); until then a handled signal ends
   the process, plainly. */
#include <stdint.h>
#include "asm/trap.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../kprintf.h"

void arch_signal_frame(struct proc *p, struct trapframe *tf, int sig, const struct k_sigaction *a,
                       uint64_t sp, const struct sig_stack *uss, uint64_t back)
{
    (void)tf; (void)a; (void)sp; (void)uss; (void)back;
    kprintf("gibux: pid %d: no signal frames on this arch yet (signal %d)\n", p->pid, sig);
    proc_kill_self(sig);
}

uint64_t signal_frame_size(void)
{
    return 0;
}

long sys_rt_sigreturn(struct trapframe *tf)
{
    (void)tf;
    return -ENOSYS;
}

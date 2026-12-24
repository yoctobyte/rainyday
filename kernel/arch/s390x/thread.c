/* Rainyday s390x: a thread's state besides its registers: the floating-point
   and vector ones, in its kernel-stack block (asm/fpu.h). The TLS pointer is
   the frame's a0 and a1. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/smp.h"
#include "asm/thread.h"
#include "asm/trap.h"
#include "asm/unistd.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../uaccess.h"
#include "../../lib/string.h"
#include "s390.h"

uint64_t arch_thread_extra(void)
{
    return sizeof(struct fpstate) + 16; /* the area and its alignment */
}

void arch_thread_init(struct proc *p, uint8_t *block)
{
    p->arch.fp = (struct fpstate *)(((uint64_t)block + 15) & ~15UL);
    memset(p->arch.fp, 0, sizeof *p->arch.fp);
}

/* the debugger's step: an event after each instruction, wherever it is, when
   the PSW asks (PER; loaded only then, so that nothing else pays) */
void step_load(struct proc *p)
{
    static uint8_t loaded[MAXCPU];
    int on = p->tf && (p->tf->mask & PSW_PER) != 0, me = cpu_index();
    if (on == loaded[me])
        return;
    uint64_t cr[3] = { on ? 0x40000000UL : 0, 0, on ? ~0UL : 0 };       /* instruction fetches, from, to */
    __asm__ volatile ("lctlg %%c9, %%c11, %0" : : "Q"(cr));
    loaded[me] = (uint8_t)on;
}

void arch_switch_in(struct proc *p)
{
    fpu_restore(p->arch.fp, cpu_vectors);
    step_load(p);
}

void arch_switch_out(struct proc *p) { fpu_save(p->arch.fp, cpu_vectors); }

void arch_thread_fork(struct proc *c, struct proc *p, int settls, uint64_t tls)
{
    fpu_save(p->arch.fp, cpu_vectors);
    *c->arch.fp = *p->arch.fp;
    if (settls) {
        c->tf->acrs[0] = (uint32_t)(tls >> 32);
        c->tf->acrs[1] = (uint32_t)tls;
    }
}

void arch_thread_exec(struct proc *p)
{
    memset(p->arch.fp, 0, sizeof *p->arch.fp);
    fpu_restore(p->arch.fp, cpu_vectors);
}

void arch_thread_sync(struct proc *p) { fpu_save(p->arch.fp, cpu_vectors); }
void fpu_reload(struct proc *p) { fpu_restore(p->arch.fp, cpu_vectors); }

/* below tf: the frame of the function swtch returns from, r6 to r15 in it */
uint64_t arch_initial_ctx(struct trapframe *tf)
{
    uint64_t *sp = (uint64_t *)((uint8_t *)tf - FRAME);
    memset(sp, 0, FRAME);
    sp[14] = (uint64_t)fork_trampoline;
    sp[15] = (uint64_t)sp;
    return (uint64_t)sp;
}

long arch_dispatch(struct trapframe *tf)
{
    if (tf->code == __NR_sigreturn)     /* a handler's without SA_SIGINFO: the frame is the same */
        return sys_rt_sigreturn(tf);
    return -ENOSYS;
}

/* Rainyday aarch64: a thread's state besides its registers: the FP/SIMD
   registers (in its kernel-stack block) and the TLS pointer. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/smp.h"
#include "asm/thread.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../lib/string.h"
#include "arm64.h"

static const struct fpstate clean;      /* all zeros: round to nearest, no traps */

uint64_t arch_thread_extra(void)
{
    return sizeof(struct fpstate) + 16; /* the area and its alignment */
}

void arch_thread_init(struct proc *p, uint8_t *block)
{
    p->arch.fp = (struct fpstate *)(((uint64_t)block + 15) & ~15UL);
    *p->arch.fp = clean;
}

void arch_switch_in(struct proc *p)
{
    fpu_restore(p->arch.fp);
    write_sysreg(p->arch.tls, tpidr_el0);
    static int stepping[MAXCPU];        /* MDSCR_EL1.SS, as it stands */
    if (p->arch.step != stepping[cpu_index()]) {
        stepping[cpu_index()] = p->arch.step;
        write_sysreg((uint64_t)p->arch.step, mdscr_el1);
    }
}

void arch_switch_out(struct proc *p)
{
    fpu_save(p->arch.fp);
    p->arch.tls = read_sysreg(tpidr_el0);
}

void arch_thread_fork(struct proc *c, struct proc *p, int settls, uint64_t tls)
{
    fpu_save(p->arch.fp);
    *c->arch.fp = *p->arch.fp;
    c->arch.tls = settls ? tls : read_sysreg(tpidr_el0);
}

void arch_thread_exec(struct proc *p)
{
    p->arch.tls = 0;
    write_sysreg(0, tpidr_el0);
    *p->arch.fp = clean;
    fpu_restore(&clean);
}

void arch_thread_sync(struct proc *p)
{
    fpu_save(p->arch.fp);
    p->arch.tls = read_sysreg(tpidr_el0);
}

/* below tf: swtch's saved x29, x30 (its return address), x19..x28 */
uint64_t arch_initial_ctx(struct trapframe *tf)
{
    uint64_t *sp = (uint64_t *)tf - 12;
    memset(sp, 0, 12 * 8);
    sp[1] = (uint64_t)fork_trampoline;
    return (uint64_t)sp;
}

long arch_dispatch(struct trapframe *tf)
{
    (void)tf;
    return -ENOSYS;
}

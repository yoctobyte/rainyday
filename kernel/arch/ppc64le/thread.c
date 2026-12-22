/* Rainyday ppc64le: a thread's state besides its registers: the
   floating-point and vector ones, in its kernel-stack block (asm/fpu.h). The TLS
   pointer is r13 of the frame. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/smp.h"
#include "asm/thread.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../lib/string.h"
#include "ppc64.h"

static const struct fpstate clean;      /* all zeros: round to nearest */

uint64_t arch_thread_extra(void)
{
    return sizeof(struct fpstate) + 16; /* the area and its alignment */
}

static void load(const struct fpstate *f) { fpu_restore(f); }
static void save(struct fpstate *f) { fpu_save(f); }

void arch_thread_init(struct proc *p, uint8_t *block)
{
    p->arch.fp = (struct fpstate *)(((uint64_t)block + 15) & ~15UL);
    *p->arch.fp = clean;
}

void arch_switch_in(struct proc *p) { load(p->arch.fp); }
void arch_switch_out(struct proc *p) { save(p->arch.fp); }

void arch_thread_fork(struct proc *c, struct proc *p, int settls, uint64_t tls)
{
    save(p->arch.fp);
    *c->arch.fp = *p->arch.fp;
    if (settls)
        c->tf->x[13] = tls;
}

void arch_thread_exec(struct proc *p)
{
    *p->arch.fp = clean;
    load(p->arch.fp);
}

void arch_thread_sync(struct proc *p) { save(p->arch.fp); }
void fpu_reload(struct proc *p) { load(p->arch.fp); }

/* below tf and its header: swtch's frame, its return address at 184 */
uint64_t arch_initial_ctx(struct trapframe *tf)
{
    uint64_t *sp = (uint64_t *)((uint64_t)tf - TF_HEAD - 192);
    memset(sp, 0, 192 + TF_HEAD);
    sp[184 / 8] = (uint64_t)fork_trampoline;
    return (uint64_t)sp;
}

long arch_dispatch(struct trapframe *tf)
{
    (void)tf;
    return -ENOSYS;
}

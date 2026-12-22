/* Rainyday loongarch64: a thread's state besides its registers: the
   floating-point and vector ones, in its kernel-stack block (asm/fpu.h). What
   is not in use yet of it is zeros there. The TLS pointer is $tp, r2 of the frame. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/smp.h"
#include "asm/thread.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../lib/string.h"
#include "loongarch.h"

static const struct fpstate clean = { .level = 1 };     /* all zeros: round to nearest */

uint64_t arch_thread_extra(void)
{
    return sizeof(struct fpstate) + 32; /* the area and its alignment */
}

/* p's state, as p->arch.fp has it, into the CPU */
static void load(const struct fpstate *f)
{
    csr_write(CSR_EUEN, (1u << f->level) - 1);
    fpu_restore(f, (int)f->level);
}

static void save(struct fpstate *f)
{
    fpu_save(f, (int)f->level);
}

int vector_first_use(struct proc *p, uint64_t vector)
{
    uint32_t want = vector == EXC_LSX_OFF ? 2 : 3;
    struct fpstate *f = p->arch.fp;
    if ((int)want > cpu_vectors || f->level >= want)
        return 0;
    save(f);
    f->level = want;
    load(f);
    return 1;
}

void arch_thread_init(struct proc *p, uint8_t *block)
{
    p->arch.fp = (struct fpstate *)(((uint64_t)block + 31) & ~31UL);
    *p->arch.fp = clean;
}

void arch_switch_in(struct proc *p) { load(p->arch.fp); }
void arch_switch_out(struct proc *p) { save(p->arch.fp); }

void arch_thread_fork(struct proc *c, struct proc *p, int settls, uint64_t tls)
{
    save(p->arch.fp);
    *c->arch.fp = *p->arch.fp;
    if (settls)
        c->tf->x[2] = tls;
}

void arch_thread_exec(struct proc *p)
{
    *p->arch.fp = clean;
    load(p->arch.fp);
}

void arch_thread_sync(struct proc *p) { save(p->arch.fp); }
void fpu_reload(struct proc *p) { load(p->arch.fp); }

/* below tf: swtch's saved ra, fp, s0..s8, and 8 bytes of nothing */
uint64_t arch_initial_ctx(struct trapframe *tf)
{
    uint64_t *sp = (uint64_t *)tf - 12;
    memset(sp, 0, 12 * 8);
    sp[0] = (uint64_t)fork_trampoline;
    return (uint64_t)sp;
}

long arch_dispatch(struct trapframe *tf)
{
    (void)tf;
    return -ENOSYS;
}

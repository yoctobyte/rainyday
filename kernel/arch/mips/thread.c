/* Rainyday mips: a thread's state besides its registers: the floating-point
   registers (in its kernel-stack block), the TLS pointer; and the system
   calls only MIPS has. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/smp.h"
#include "asm/thread.h"
#include "asm/trap.h"
#include "asm/unistd.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../lib/string.h"
#include "../common/common.h"
#include "mips.h"

static const struct fpstate clean;      /* all zeros: round to nearest */

static void load(struct proc *p)
{
    if (fpu_there)
        fpu_restore(p->arch.fp);
    if (tls_there)
        write_c0(p->arch.tls, 4, 2);    /* UserLocal */
}

uint64_t arch_thread_extra(void)
{
    return sizeof(struct fpstate) + 8;  /* the area and its alignment */
}

void arch_thread_init(struct proc *p, uint8_t *block)
{
    p->arch.fp = (struct fpstate *)(((unsigned long)block + 7) & ~7UL);
    *p->arch.fp = clean;
}

void arch_switch_in(struct proc *p) { load(p); }
void arch_switch_out(struct proc *p) { arch_thread_sync(p); }

void arch_thread_fork(struct proc *c, struct proc *p, int settls, uint64_t tls)
{
    arch_thread_sync(p);
    *c->arch.fp = *p->arch.fp;
    c->arch.tls = settls ? (uint32_t)tls : p->arch.tls;
}

void arch_thread_exec(struct proc *p)
{
    p->arch.tls = 0;
    *p->arch.fp = clean;
    load(p);
}

void arch_thread_sync(struct proc *p)   /* (the TLS pointer: only the kernel sets it) */
{
    if (fpu_there)
        fpu_save(p->arch.fp);
}

/* below tf: swtch's return address, s0..s7 and fp */
uint64_t arch_initial_ctx(struct trapframe *tf)
{
    uint32_t *sp = (uint32_t *)tf - 10;
    memset(sp, 0, 10 * 4);
    sp[0] = (uint32_t)(unsigned long)fork_trampoline;
    return (uint32_t)(unsigned long)sp;
}

void tf_start_user(struct trapframe *tf, uint64_t entry, uint64_t sp)
{
    tf->pc = (uint32_t)entry;
    tf->x[25] = (uint32_t)entry;        /* t9: a function's own address, position-independent code's way */
    tf->x[29] = (uint32_t)sp;
    tf->status = (fpu_there ? ST_CU1 : 0) | ST_UM | ST_IE | (read_c0(12, 0) & ST_IM);
}

/* cacheflush(address, bytes, which): a program wrote code there. The pages it
   has mapped (one not there yet is made ready when it comes: vm_map) */
static long cacheflush(uint32_t start, uint32_t n)
{
    if (start >= USER_TOP || n > USER_TOP - start)
        return -EFAULT;
    for (uint32_t va = start & ~4095u; va < start + n; va += 4096) {
        uint64_t pa = vm_lookup(current->mm->pml4, va);
        if (pa && frame_is_ram(pa))
            sync_code(pa, 4096);
    }
    return 0;
}

long arch_dispatch(struct trapframe *tf)
{
    switch (tf_nr(tf)) {
    case __NR_set_thread_area:
        current->arch.tls = tf->arg[0];
        if (tls_there)
            write_c0(tf->arg[0], 4, 2);
        return 0;
    case __NR_cacheflush:
        return cacheflush(tf->arg[0], tf->arg[1]);
    }
    return -ENOSYS;
}

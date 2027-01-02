/* Rainyday arm: a thread's state besides its registers: the VFP and NEON
   registers (in its kernel-stack block), the TLS pointer; and the system
   calls only ARM has. */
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
#include "../common/old32.h"
#include "../../lib/string.h"
#include "arm.h"

static const struct fpstate clean;      /* all zeros: round to nearest */

static void set_tls(uint32_t v) { write_cp(v, 0, c13, c0, 3); }         /* TPIDRURO */
static uint32_t get_urw(void) { return read_cp(0, c13, c0, 2); }
static void set_urw(uint32_t v) { write_cp(v, 0, c13, c0, 2); }

uint64_t arch_thread_extra(void)
{
    return sizeof(struct fpstate) + 8;  /* the area and its alignment */
}

void arch_thread_init(struct proc *p, uint8_t *block)
{
    p->arch.fp = (struct fpstate *)(((unsigned long)block + 7) & ~7UL);
    *p->arch.fp = clean;
}

void arch_switch_in(struct proc *p)
{
    fpu_restore(p->arch.fp);
    set_tls(p->arch.tls);
    set_urw(p->arch.urw);
}

void arch_switch_out(struct proc *p)
{
    arch_thread_sync(p);
}

void arch_thread_fork(struct proc *c, struct proc *p, int settls, uint64_t tls)
{
    arch_thread_sync(p);
    *c->arch.fp = *p->arch.fp;
    c->arch.tls = settls ? (uint32_t)tls : p->arch.tls;
    c->arch.urw = p->arch.urw;
}

void arch_thread_exec(struct proc *p)
{
    p->arch.tls = p->arch.urw = 0;
    set_tls(0);
    set_urw(0);
    *p->arch.fp = clean;
    fpu_restore(&clean);
}

void arch_thread_sync(struct proc *p)   /* (the TLS pointer: only the kernel sets it) */
{
    fpu_save(p->arch.fp);
    p->arch.urw = get_urw();
}

/* below tf: swtch's saved r3..r11 and its return address */
uint64_t arch_initial_ctx(struct trapframe *tf)
{
    uint32_t *sp = (uint32_t *)tf - 10;
    memset(sp, 0, 10 * 4);
    sp[9] = (uint32_t)(unsigned long)fork_trampoline;
    return (uint32_t)(unsigned long)sp;
}

/* the helpers of kuser.S at their addresses, for every program: the
   kernel's half, its one page a program may read and run */
void kuser_init(void)
{
    extern const char kuser_code[], kuser_code_end[], sigreturn_code[], sigreturn_code_end[];
    uint64_t pa = frame_alloc(), n = (uint64_t)(kuser_code_end - kuser_code);
    if (!pa)
        return;
    memcpy((uint8_t *)P2V(pa) + 4096 - n, kuser_code, n);
    memcpy((uint8_t *)P2V(pa) + (SIGRETURN_CODE & 4095), sigreturn_code, (size_t)(sigreturn_code_end - sigreturn_code));
    sync_code(pa, 4096);
    vm_map(vm_kernel_pml4(), 0xFFFF0000, pa, PTE_U);
}

/* cacheflush(start, end, 0): a program wrote code there. The pages it has
   mapped (one not there yet is made ready when it comes: vm_map) */
static long cacheflush(uint32_t start, uint32_t end, uint32_t flags)
{
    if (flags || end < start)
        return -EINVAL;
    if (end > USER_TOP)
        return -EFAULT;
    for (uint32_t va = start & ~4095u; va < end; va += 4096) {
        uint64_t pa = vm_lookup(current->mm->pml4, va);
        if (pa && frame_is_ram(pa))
            sync_code(pa, 4096);
    }
    return 0;
}

long arch_dispatch(struct trapframe *tf)
{
    switch (tf->r[7]) {
    case __NR_sigreturn:
        return arm_sigreturn(tf);
    case __ARM_NR_set_tls:
        current->arch.tls = tf->orig_r0;
        set_tls(tf->orig_r0);
        return 0;
    case __ARM_NR_get_tls:
        return (long)current->arch.tls;
    case __ARM_NR_cacheflush:
        return cacheflush(tf->orig_r0, tf->r[1], tf->r[2]);
    }
    return old32_call(tf, tf->r[7]);
}

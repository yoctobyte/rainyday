/* Rainyday x86-64: a thread's state besides its registers: the FPU area
   (in its kernel-stack block) and the FS and GS bases; arch_prctl. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/cpu.h"
#include "asm/thread.h"
#include "asm/trap.h"
#include "asm/unistd.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../lib/string.h"
#include "../../uaccess.h"

uint64_t arch_thread_extra(void)
{
    return fpu_size + 64;               /* the area and its alignment */
}

void arch_thread_init(struct proc *p, uint8_t *block)
{
    p->arch.fx = (uint8_t *)(((uint64_t)block + 63) & ~63UL);
    memcpy(p->arch.fx, fpu_clean, fpu_size);
}

void arch_switch_in(struct proc *p)
{
    fpu_restore(p->arch.fx);
    cpu_set_fs_base(p->arch.fs_base);
    cpu_set_gs_base(p->arch.gs_base);
}

void arch_switch_out(struct proc *p)
{
    fpu_save(p->arch.fx);
    p->arch.fs_base = cpu_fs_base();
    p->arch.gs_base = cpu_gs_base();
}

void arch_thread_fork(struct proc *c, struct proc *p, int settls, uint64_t tls)
{
    fpu_save(p->arch.fx);
    memcpy(c->arch.fx, p->arch.fx, fpu_size);
    c->arch.fs_base = settls ? tls : cpu_fs_base();
    c->arch.gs_base = cpu_gs_base();
}

void arch_thread_exec(struct proc *p)
{
    p->arch.fs_base = p->arch.gs_base = 0;
    cpu_set_fs_base(0);
    cpu_set_gs_base(0);
    fpu_restore(fpu_clean);
}

void arch_thread_sync(struct proc *p)
{
    fpu_save(p->arch.fx);
}

/* below tf: swtch's return address and six zeros for its callee-saved pops */
uint64_t arch_initial_ctx(struct trapframe *tf)
{
    uint64_t *sp = (uint64_t *)tf;
    *--sp = (uint64_t)fork_trampoline;
    for (int i = 0; i < 6; i++)
        *--sp = 0;
    return (uint64_t)sp;
}

#define ARCH_SET_GS 0x1001
#define ARCH_SET_FS 0x1002
#define ARCH_GET_FS 0x1003
#define ARCH_GET_GS 0x1004

static long sys_arch_prctl(int code, unsigned long addr)
{
    switch (code) {
    case ARCH_SET_FS:                   /* (a non-canonical base faults in wrmsr) */
        if (addr >= USER_TOP) return -EPERM;
        cpu_set_fs_base(addr); return 0;
    case ARCH_SET_GS:
        if (addr >= USER_TOP) return -EPERM;
        cpu_set_gs_base(addr); return 0;
    case ARCH_GET_FS: {
        uint64_t v = cpu_fs_base();
        return put_user(v, addr);
    }
    case ARCH_GET_GS: {
        uint64_t v = cpu_gs_base();
        return put_user(v, addr);
    }
    }
    return -EINVAL;
}

long arch_dispatch(struct trapframe *tf)
{
    if (tf_nr(tf) == __NR_arch_prctl)
        return sys_arch_prctl((int)tf_arg(tf, 0), tf_arg(tf, 1));
    /* I/O ports straight to a process: never here (a driver gets its
       device's ports through the gate, VFIO); EPERM, as Linux in
       lockdown, so SANE's parallel-port probes and the like fall back */
    if (tf_nr(tf) == __NR_iopl || tf_nr(tf) == __NR_ioperm)
        return -EPERM;
    return -ENOSYS;
}

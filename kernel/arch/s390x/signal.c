/* Rainyday s390x: a signal handler's frame, Linux's (arch/s390/kernel/signal.c;
   uapi asm/ucontext.h, sigcontext.h): room for a function's registers, a
   siginfo, a ucontext with the interrupted registers, the signal mask, and
   the vector registers' other parts. The handler returns to sa_restorer,
   or without one to the vDSO's rt_sigreturn. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/trap.h"
#include "asm/vdso.h"
#include "asm/unistd.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../vdso.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "../../uaccess.h"
#include "s390.h"

#define UC_VXRS 2

struct frame {
    uint8_t callee[FRAME];
    union {
        struct {
            uint16_t svc, pad0[3];      /* (SVC rt_sigreturn: how an unwinder knows such a frame) */
            uint8_t info[128];
        };
        uint64_t old[2];                /* without SA_SIGINFO, struct sigcontext: the mask, where the registers are */
    };
    uint64_t uc_flags, uc_link;
    uint64_t ss_sp;
    int32_t ss_flags, pad1;
    uint64_t ss_size;
    uint64_t mask, pc, x[16];           /* _s390_regs_common */
    uint32_t acrs[16];
    uint32_t fpc, pad2;                 /* _s390_fp_regs */
    uint64_t f[16];
    uint64_t sigmask;
    uint8_t unused[120];
    uint64_t v_low[16], v_high[16][2];  /* _sigregs_ext */
    uint8_t reserved[128];
};
_Static_assert(__builtin_offsetof(struct frame, info) == 168 && __builtin_offsetof(struct frame, mask) == 296 + 40 &&
               __builtin_offsetof(struct frame, v_low) - __builtin_offsetof(struct frame, sigmask) == 128, "rt_sigframe");

void arch_signal_frame(struct proc *p, struct trapframe *tf, int sig, const struct k_sigaction *a,
                       uint64_t sp, const struct sig_stack *uss, uint64_t back)
{
    uint64_t restorer = a->flags & SA_RESTORER ? a->restorer : vdso_code_at(p, vdso_rt_sigreturn);
    if (!restorer) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d: signal %d has a handler, but there is no vDSO to return to\n", p->pid, sig);
        proc_kill_self(sig);
    }
    arch_thread_sync(p);
    const struct fpstate *s = p->arch.fp;
    uint64_t fsp = (sp - sizeof(struct frame)) & ~7UL, handler = a->handler;
    static struct frame f;              /* (large; under the big lock, and nothing here sleeps but the copy, last) */
    memset(&f, 0, sizeof f);
    f.svc = 0x0A00 | __NR_rt_sigreturn;
    siginfo_out(sig, &p->siginfo[sig], f.info);
    int rt = (a->flags & SA_SIGINFO) != 0;
    if (!rt) {                          /* (its return is the old call, 119: the same here) */
        f.old[0] = back;
        f.old[1] = fsp + __builtin_offsetof(struct frame, mask);
    }
    f.uc_flags = cpu_vectors ? UC_VXRS : 0;
    f.ss_sp = uss->sp;
    f.ss_size = uss->size;
    f.ss_flags = uss->flags;
    f.sigmask = back;
    f.mask = tf->mask & ~PSW_PER;
    f.pc = tf->pc;
    memcpy(f.x, tf->x, sizeof f.x);
    memcpy(f.acrs, tf->acrs, sizeof f.acrs);
    f.fpc = s->fpc;
    for (int i = 0; i < 16; i++) {
        f.f[i] = s->v[i][0];
        f.v_low[i] = s->v[i][1];
        f.v_high[i][0] = s->v[16 + i][0];
        f.v_high[i][1] = s->v[16 + i][1];
    }
    *(uint64_t *)f.callee = tf->x[15];  /* the frames' chain */
    if (copy_to_user(fsp, &f, sizeof f)) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d: no stack for signal %d\n", p->pid, sig);
        p->sig_frame_failed = 1;        /* (signal_deliver makes it a SIGSEGV) */
        return;
    }
    tf->mask = PSW_USER | (tf->mask & PSW_PER);
    tf->pc = handler;
    tf->x[14] = restorer;
    tf->x[15] = fsp;
    tf->x[2] = (uint64_t)sig;
    tf->x[3] = fsp + (rt ? __builtin_offsetof(struct frame, info) : __builtin_offsetof(struct frame, old));
    tf->x[4] = fsp + __builtin_offsetof(struct frame, uc_flags);
    tf->vector = VEC_EXT;               /* not a system call's return any more */
}

/* the most a signal's frame takes (AT_MINSIGSTKSZ) */
uint64_t signal_frame_size(void)
{
    return sizeof(struct frame) + 8;
}

long sys_rt_sigreturn(struct trapframe *tf)
{
    struct proc *p = current;
    struct frame f;
    if (copy_from_user(&f, tf_sp(tf), sizeof f))
        proc_kill_self(SIGSEGV);        /* (as Linux: a bad frame) */
    struct fpstate *s = p->arch.fp;
    arch_thread_sync(p);
    s->fpc = fpc_clean(f.fpc);
    for (int i = 0; i < 16; i++) {
        s->v[i][0] = f.f[i];
        if (!(f.uc_flags & UC_VXRS))
            continue;
        s->v[i][1] = f.v_low[i];
        s->v[16 + i][0] = f.v_high[i][0];
        s->v[16 + i][1] = f.v_high[i][1];
    }
    fpu_reload(p);
    tf->mask = PSW_USER | (tf->mask & PSW_PER) | (f.mask & (PSW_CC | PSW_PM));
    tf->pc = f.pc;
    memcpy(tf->x, f.x, sizeof f.x);
    memcpy(tf->acrs, f.acrs, sizeof f.acrs);
    signal_set_blocked(p, f.sigmask);
    signal_set_altstack(p, f.ss_sp, f.ss_size, (uint32_t)f.ss_flags, tf_sp(tf));     /* errors ignored */
    tf->vector = VEC_EXT;
    return (long)tf->x[2];              /* entry.S stores this into r2: unchanged */
}

/* Rainyday ppc64le: a signal handler's frame, Linux's (arch/powerpc/include/
   uapi/asm/ucontext.h, sigcontext.h), above a stack header of 128 bytes: a
   ucontext with the interrupted registers, the signal mask, the floating-point
   and vector registers; where there was code to return by (six words); the
   addresses of the siginfo and the ucontext; the siginfo. The handler returns
   to the vDSO's code. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/trap.h"
#include "asm/vdso.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../vdso.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "../../uaccess.h"
#include "ppc64.h"

#define HEADER 128

struct ucontext_k {
    uint64_t uc_flags, uc_link;
    uint64_t ss_sp;
    int32_t ss_flags, pad;
    uint64_t ss_size;
    uint64_t sigmask;
    uint64_t unused[15];                /* (room for 1024 signals) */
    /* sigcontext */
    uint64_t unused2[4];
    int32_t signal, pad0;
    uint64_t handler, oldmask, regs;
    uint64_t gp[48];
    uint64_t fp[33];                    /* f0..f31, the FPSCR */
    uint64_t v_regs;                    /* where, 16-aligned, in what follows: v0..v31, VSCR, VRSAVE, VSX's other halves */
    uint64_t room[101];
};

struct frame {
    struct ucontext_k uc;
    uint64_t unused[2];
    uint32_t tramp[6];
    uint64_t pinfo, puc;
    uint8_t info[128];
};
_Static_assert(__builtin_offsetof(struct ucontext_k, gp) == 168 + 64, "sigcontext");
_Static_assert(sizeof(struct ucontext_k) == 168 + 64 + 384 + 264 + 8 + 808, "sigcontext");

/* the vector registers as the frame has them */
struct vectors_k {
    uint64_t v[32][2], vscr[2], vrsave[2], low[32];
};
_Static_assert(sizeof(struct vectors_k) + 8 == 101 * 8 + 0, "vmx_reserve");

/* A system call's end, as programs are told: an error's number, positive, and
   CR0's SO. Once: then the frame is no call's any more */
void syscall_result(struct trapframe *tf)
{
    if (tf->vector != SYSCALL_VECTOR)
        return;
    tf->vector = VEC_NONE;
    tf->cr &= ~0x10000000UL;
    if (tf->x[3] >= (uint64_t)-4095) {
        tf->x[3] = -tf->x[3];
        tf->cr |= 0x10000000;
    }
}

void arch_signal_frame(struct proc *p, struct trapframe *tf, int sig, const struct k_sigaction *a,
                       uint64_t sp, const struct sig_stack *uss, uint64_t back)
{
    uint64_t handler = a->handler, restorer = vdso_code_at(p, vdso_rt_sigreturn);
    if (!restorer) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d: signal %d has a handler, but there is no vDSO to return to\n", p->pid, sig);
        proc_kill_self(sig);
    }
    syscall_result(tf);
    arch_thread_sync(p);
    const struct fpstate *s = p->arch.fp;
    uint64_t at = (sp - sizeof(struct frame)) & ~15UL, newsp = at - HEADER;
    uint64_t room = at + __builtin_offsetof(struct frame, uc.room), v_at = (room + 15) & ~15UL;
    struct frame f;
    struct vectors_k v;
    memset(&f, 0, sizeof f);
    memset(&v, 0, sizeof v);
    f.uc.ss_sp = uss->sp;
    f.uc.ss_size = uss->size;
    f.uc.ss_flags = uss->flags;
    f.uc.sigmask = back;
    f.uc.signal = sig;
    f.uc.handler = handler;
    f.uc.oldmask = back;
    f.uc.regs = at + __builtin_offsetof(struct frame, uc.gp);
    memcpy(f.uc.gp, tf, 44 * 8);
    f.uc.gp[33] = MSR_USER;
    for (int i = 0; i < 32; i++) {
        f.uc.fp[i] = s->vsr[i][1];
        v.low[i] = s->vsr[i][0];
    }
    f.uc.fp[32] = s->fpscr;
    memcpy(v.v, s->vsr[32], sizeof v.v);
    memcpy(v.vscr, s->vscr, 16);
    v.vrsave[0] = s->vrsave;
    f.uc.v_regs = v_at;
    memcpy((uint8_t *)f.uc.room + (v_at - room), &v, sizeof v);
    f.pinfo = at + __builtin_offsetof(struct frame, info);
    f.puc = at;
    siginfo_out(sig, &p->siginfo[sig], f.info);
    uint64_t chain[2] = { tf_sp(tf), 0 };
    if (copy_to_user(at, &f, sizeof f) || copy_to_user(newsp, chain, sizeof chain)) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d: no stack for signal %d\n", p->pid, sig);
        p->sig_frame_failed = 1;        /* (signal_deliver makes it a SIGSEGV) */
        return;
    }
    tf->pc = handler;
    tf->x[12] = handler;
    tf->lr = restorer;
    tf->x[1] = newsp;
    tf->x[3] = (uint64_t)sig;
    tf->x[4] = f.pinfo;
    tf->x[5] = at;
    tf->x[6] = at;
    tf->result = 0;
}

/* the most a signal's frame takes (AT_MINSIGSTKSZ) */
uint64_t signal_frame_size(void)
{
    return sizeof(struct frame) + HEADER + USER_RED_ZONE + 16;
}

long sys_rt_sigreturn(struct trapframe *tf)
{
    struct proc *p = current;
    uint64_t at = tf_sp(tf);            /* (the vDSO's code has taken the header off) */
    struct ucontext_k uc;
    struct vectors_k v;
    int vec = 0;
    if ((at & 15) || copy_from_user(&uc, at, sizeof uc))
        proc_kill_self(SIGSEGV);        /* (as Linux: a bad frame) */
    if (uc.v_regs && (uc.gp[33] & (MSR_VEC | MSR_VSX))) {
        vec = 1;
        if (copy_from_user(&v, uc.v_regs, sizeof v))
            proc_kill_self(SIGSEGV);
    }
    arch_thread_sync(p);
    struct fpstate *s = p->arch.fp;
    for (int i = 0; i < 32; i++) {
        s->vsr[i][1] = uc.fp[i];
        if (vec)
            s->vsr[i][0] = v.low[i];
    }
    s->fpscr = uc.fp[32];
    if (vec) {
        memcpy(s->vsr[32], v.v, sizeof v.v);
        memcpy(s->vscr, v.vscr, 16);
        s->vrsave = (uint32_t)v.vrsave[0];
    }
    fpu_reload(p);
    memcpy(tf->x, uc.gp, 32 * 8);
    tf->pc = uc.gp[32];
    tf->orig_r3 = uc.gp[34];
    tf->ctr = uc.gp[35];
    tf->lr = uc.gp[36];
    tf->xer = uc.gp[37];
    tf->cr = uc.gp[38];
    signal_set_blocked(p, uc.sigmask);
    signal_set_altstack(p, uc.ss_sp, uc.ss_size, (uint32_t)uc.ss_flags, tf_sp(tf));     /* errors ignored */
    tf->vector = VEC_NONE;
    return (long)tf->x[3];              /* entry.S stores this into r3: unchanged */
}

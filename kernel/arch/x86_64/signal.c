/* Rainyday x86-64: a signal handler's frame, Linux's: a struct rt_sigframe
   on the user stack (return address = the program's sa_restorer, a
   ucontext with the interrupted registers and signal mask, a siginfo) and
   the x87/SSE state (FXSAVE, or XSAVE's area) below it; rt_sigreturn puts
   it all back. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/trap.h"
#include "asm/layout.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "../../kmalloc.h"
#include "../../uaccess.h"

struct sigcontext_k {
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rdi, rsi, rbp, rbx, rdx, rax, rcx, rsp, rip, eflags;
    uint16_t cs, gs, fs, ss;
    uint64_t err, trapno, oldmask, cr2;
    uint64_t fpstate;
    uint64_t reserved[8];
};

struct ucontext_k {
    uint64_t uc_flags, uc_link;
    uint64_t ss_sp;
    int32_t ss_flags, pad;
    uint64_t ss_size;
    struct sigcontext_k mc;
    uint64_t sigmask;
};

struct siginfo_k {
    int32_t si_signo, si_errno, si_code, pad;
    int32_t si_pid, si_uid;
    uint8_t rest[104];
};

#define UC_FP_XSTATE         1
#define UC_SIGCONTEXT_SS     2
#define UC_STRICT_RESTORE_SS 4

struct rt_sigframe {
    uint64_t pretcode;
    struct ucontext_k uc;
    struct siginfo_k info;
};

_Static_assert(sizeof(struct sigcontext_k) == 256, "sigcontext");
_Static_assert(sizeof(struct ucontext_k) == 304, "ucontext");
_Static_assert(sizeof(struct siginfo_k) == 128, "siginfo");
_Static_assert(sizeof(struct rt_sigframe) == 8 + 304 + 128, "rt_sigframe");

/* no room for the frame on the program's stack: told to signal_deliver,
   which makes it a SIGSEGV as Linux's force_sigsegv (to the program's
   SIGSEGV handler, if it has one; signal06). Nothing of the thread's
   registers or FPU has been changed yet. */
static void no_stack(struct proc *p, int sig)
{
    if (kprintf_ratelimit())
        kprintf("rainyday: pid %d: no stack for signal %d\n", p->pid, sig);
    p->sig_frame_failed = 1;
}

void arch_signal_frame(struct proc *p, struct trapframe *tf, int sig, const struct k_sigaction *a,
                       uint64_t sp, const struct sig_stack *uss, uint64_t back)
{
    uint64_t handler = a->handler, restorer = a->restorer;
    /* the FPU state: XSAVE's area and FP_XSTATE_MAGIC2 after it, or
       FXSAVE's 512 bytes */
    sp = (sp - (fpu_xfeatures ? fpu_size + 4 : 512)) & ~63UL;
    uint64_t fp = sp;
    sp -= sizeof(struct rt_sigframe);
    sp = (sp & ~15UL) - 8;              /* as if called: rsp + 8 is 16-aligned */

    /* the frame is made here and copied out; a stack it cannot be
       written to is SIGSEGV */
    struct rt_sigframe f;
    memset(&f, 0, sizeof f);
    f.pretcode = restorer;
    struct sigcontext_k *mc = &f.uc.mc;
    mc->r8 = tf->r8;   mc->r9 = tf->r9;   mc->r10 = tf->r10; mc->r11 = tf->r11;
    mc->r12 = tf->r12; mc->r13 = tf->r13; mc->r14 = tf->r14; mc->r15 = tf->r15;
    mc->rdi = tf->rdi; mc->rsi = tf->rsi; mc->rbp = tf->rbp; mc->rbx = tf->rbx;
    mc->rdx = tf->rdx; mc->rax = tf->rax; mc->rcx = tf->rcx; mc->rsp = tf->rsp;
    mc->rip = tf->rip; mc->eflags = tf->rflags;
    mc->cs = (uint16_t)tf->cs;          /* (USER32_CS for a thread in compat mode: 0201) */
    mc->ss = (uint16_t)tf->ss;
    mc->trapno = tf->vector < 32 ? tf->vector : 0;
    mc->err = tf->vector < 32 ? tf->error : 0;
    mc->oldmask = back;
    mc->fpstate = fp;
    f.uc.uc_flags = UC_SIGCONTEXT_SS | UC_STRICT_RESTORE_SS | (fpu_xfeatures ? UC_FP_XSTATE : 0);
    f.uc.ss_sp = uss->sp;
    f.uc.ss_size = uss->size;
    f.uc.ss_flags = uss->flags;
    f.uc.sigmask = back;
    siginfo_out(sig, &p->siginfo[sig], &f.info);
    if (copy_to_user(sp, &f, sizeof f)) {
        no_stack(p, sig);
        return;
    }

    /* the FPU area as saved (a switch while a copy sleeps saves the same
       state again), then FXSAVE's software bytes, Linux's _fpx_sw_bytes,
       and the magic after XSAVE's area */
    fpu_save(p->arch.fx);
    uint8_t sw[48];
    memset(sw, 0, sizeof sw);
    if (fpu_xfeatures) {
        uint32_t w[2] = { FP_XSTATE_MAGIC1, fpu_size + 4 };
        memcpy(sw, w, 8);
        memcpy(sw + 8, &fpu_xfeatures, 8);
        memcpy(sw + 16, &fpu_size, 4);
    }
    uint32_t m2 = FP_XSTATE_MAGIC2;
    if (copy_to_user(fp, p->arch.fx, fpu_size) ||
        copy_to_user(fp + 464, sw, sizeof sw) ||
        (fpu_xfeatures && put_user(m2, fp + fpu_size))) {
        no_stack(p, sig);
        return;
    }

    tf->rdi = (uint64_t)sig;
    tf->rsi = sp + 8 + sizeof(struct ucontext_k);     /* &f.info, &f.uc as the program sees them */
    tf->rdx = sp + 8;
    tf->rax = 0;
    tf->rip = handler;
    tf->rsp = sp;
    tf->cs = USER_CS;                   /* (a 64-bit handler, whatever code the signal came in:
                                           32-bit code's left its handler in compatibility mode) */
    tf->ss = USER_DS;
    tf->rflags &= ~(uint64_t)(0x400 | 0x100);   /* DF, TF */
    tf->vector = 0;                     /* not a syscall return any more */
    fpu_restore(fpu_clean);             /* the handler starts with a clean FPU */
}

/* the most a signal's frame takes (AT_MINSIGSTKSZ): the red zone, the
   x87/SSE state and its alignment, the frame, the call's alignment */
uint64_t signal_frame_size(void)
{
    return 128 + (fpu_xfeatures ? fpu_size + 4 : 512) + 64 + sizeof(struct rt_sigframe) + 16;
}

long sys_rt_sigreturn(struct trapframe *tf)
{
    struct proc *p = current;
    uint64_t ucva = tf->rsp;            /* the handler's ret popped pretcode */
    struct ucontext_k uc;
    if (copy_from_user(&uc, ucva, sizeof uc))
        proc_kill_self(SIGSEGV);        /* (as Linux: a bad frame) */
    struct sigcontext_k *mc = &uc.mc;
    if (mc->rip >= USER_TOP)
        proc_kill_self(SIGSEGV);
    /* back into 64-bit or compat mode (0201), nothing else: an iretq the
       CPU refuses would fault in the kernel; in compat mode the rip is
       within CS's 4 GiB limit */
    uint16_t cs = mc->cs == USER32_CS ? USER32_CS : USER_CS;
    if (cs == USER32_CS && mc->rip > 0xFFFFFFFFUL)
        proc_kill_self(SIGSEGV);
    /* the frame's FPU state, copied in whole before anything changes: an
       XSAVE image when the magic numbers say so, else FXSAVE's (and the
       rest starts clean). Into a buffer of its own, not the process's
       area: a switch while a copy sleeps saves into that. */
    uint8_t *a = 0;
    if (mc->fpstate) {
        uint64_t fp = mc->fpstate;
        if (fp & 15)
            proc_kill_self(SIGSEGV);
        a = kmalloc(fpu_size);
        if (!a)
            proc_kill_self(SIGSEGV);
        memset(a, 0, fpu_size);
        if (copy_from_user(a, fp, 512)) {
            kfree(a);
            proc_kill_self(SIGSEGV);
        }
        if (fpu_xfeatures) {
            uint32_t magic1, ext, xsize, magic2 = 0;
            uint64_t xf;
            memcpy(&magic1, a + 464, 4);
            memcpy(&ext, a + 468, 4);
            memcpy(&xf, a + 472, 8);
            memcpy(&xsize, a + 480, 4);
            int x = magic1 == FP_XSTATE_MAGIC1 && xsize >= 576 && xsize <= fpu_size &&
                    ext == xsize + 4 && get_user(magic2, fp + xsize) == 0;
            uint64_t bv = 3;            /* x87 and SSE from FXSAVE's part */
            if (x && magic2 == FP_XSTATE_MAGIC2 &&
                copy_from_user(a + 512, fp + 512, xsize - 512) == 0) {
                memcpy(&bv, a + 512, 8);
                bv &= xf;
            } else {
                memset(a + 512, 0, fpu_size - 512);     /* (a copy that failed halfway) */
            }
            memset(a + 512, 0, 8);
            memcpy(a + 512, &bv, 8);
        }
    }
    tf->r8 = mc->r8;   tf->r9 = mc->r9;   tf->r10 = mc->r10; tf->r11 = mc->r11;
    tf->r12 = mc->r12; tf->r13 = mc->r13; tf->r14 = mc->r14; tf->r15 = mc->r15;
    tf->rdi = mc->rdi; tf->rsi = mc->rsi; tf->rbp = mc->rbp; tf->rbx = mc->rbx;
    tf->rdx = mc->rdx; tf->rax = mc->rax; tf->rcx = mc->rcx; tf->rsp = mc->rsp;
    tf->rip = mc->rip;
    tf->rflags = (mc->eflags & 0x40DD5) | 0x202;   /* arithmetic flags, TF, DF, AC; IF on */
    tf->cs = cs;
    tf->ss = USER_DS;
    signal_set_blocked(p, uc.sigmask);
    signal_set_altstack(p, uc.ss_sp, uc.ss_size, (uint32_t)uc.ss_flags, tf->rsp);   /* errors ignored */
    if (a) {
        memcpy(p->arch.fx, a, fpu_size);
        kfree(a);
        fpu_sanitize(p->arch.fx);
        fpu_restore(p->arch.fx);
    }
    tf->vector = 0;
    return (long)tf->rax;               /* entry.S stores this into rax: unchanged */
}

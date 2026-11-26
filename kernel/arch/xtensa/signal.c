/* Rainyday Xtensa: a signal handler's frame, Linux's layout (arch/xtensa:
   struct rt_sigframe, the parts a program reads): a siginfo, then a
   ucontext with the interrupted window's registers and the signal mask.
   The handler is entered as if called with call4 from the interrupted
   window: a4 the return address (to sa_restorer, or the kernel's
   trampoline), a6..a8 its arguments, a1 the frame. Its retw lands in the
   restorer in that window, whose a1 is still the frame, and rt_sigreturn
   finds it there.

   The 16 bytes below the interrupted stack pointer hold its caller's
   a0..a3 (user_entry spilled them there): the frame stays below them.
   No coprocessor or MAC16 state (sc_xtregs 0). */
#include <stdint.h>
#include "asm/trap.h"
#include "asm/trapframe.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../kprintf.h"
#include "../../lib/string.h"

struct sigcontext_x {
    uint32_t pc, ps, lbeg, lend, lcount, sar, acclo, acchi;
    uint32_t a[16];
    uint32_t xtregs;
};

struct ucontext_x {
    uint32_t uc_flags, uc_link;
    uint8_t uc_stack[12];               /* stack_t */
    struct sigcontext_x mc;
    uint32_t sigmask[2];
};

struct rt_sigframe {
    uint8_t info[128];
    struct ucontext_x uc;
};

_Static_assert(sizeof(struct sigcontext_x) == 100, "sigcontext");
_Static_assert(sizeof(struct ucontext_x) == 128, "ucontext");

#define PS_CALLINC_MASK (3u << 16)
#define PS_OWB_MASK     (15u << 8)

extern char sigreturn_tramp[];          /* entry.S: rt_sigreturn, for a handler without a restorer */

void arch_signal_frame(struct proc *p, struct trapframe *tf, int sig, const struct k_sigaction *a,
                       uint64_t sp, const struct sig_stack *uss, uint64_t back)
{
    uint32_t top = (uint32_t)sp - 16;   /* (the caller's save area stays) */
    uint32_t fsp = (top - sizeof(struct rt_sigframe)) & ~15u;
    if (!uvm_range_ok(p, fsp, sp - fsp)) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d: no stack for signal %d\n", p->pid, sig);
        proc_kill_self(SIGSEGV);
    }
    struct rt_sigframe *f = (struct rt_sigframe *)(unsigned long)fsp;
    memset(f, 0, sizeof *f);
    siginfo_out(sig, &p->siginfo[sig], f->info);
    struct sigcontext_x *mc = &f->uc.mc;
    mc->pc = tf->pc;
    mc->ps = tf->ps;
    mc->lbeg = tf->lbeg;
    mc->lend = tf->lend;
    mc->lcount = tf->lcount;
    mc->sar = tf->sar;
    memcpy(mc->a, tf->a, sizeof mc->a);
    stack_out(f->uc.uc_stack, uss->sp, uss->flags, uss->size);
    memcpy(f->uc.sigmask, &back, 8);

    uint32_t ra = (a->flags & SA_RESTORER) ? (uint32_t)a->restorer
                                           : (uint32_t)(unsigned long)sigreturn_tramp;
    tf->a[1] = fsp;
    tf->a[4] = (ra & 0x3FFFFFFFu) | 0x40000000u;   /* a call4's return address */
    tf->a[6] = (uint32_t)sig;
    tf->a[7] = (uint32_t)(unsigned long)f->info;
    tf->a[8] = (uint32_t)(unsigned long)&f->uc;
    tf->pc = (uint32_t)a->handler;
    tf->ps = (tf->ps & ~(PS_CALLINC_MASK | PS_OWB_MASK)) | PS_CALLINC(1);
    tf->lcount = 0;                     /* (no loop of the interrupted code's in the handler) */
    tf->vector = 0;                     /* not a syscall return any more */
}

uint64_t signal_frame_size(void)
{
    return 16 + sizeof(struct rt_sigframe) + 16 + 64;   /* save area, frame, alignment, the handler's entry */
}

long sys_rt_sigreturn(struct trapframe *tf)
{
    struct proc *p = current;
    uint32_t fsp = tf->a[1];            /* the restorer's window: a1 is the frame */
    if ((fsp & 15) || !uvm_range_ok(p, fsp, sizeof(struct rt_sigframe)))
        proc_kill_self(SIGSEGV);
    struct rt_sigframe *f = (struct rt_sigframe *)(unsigned long)fsp;
    struct sigcontext_x *mc = &f->uc.mc;
    tf->pc = mc->pc;
    tf->ps = (tf->ps & ~PS_CALLINC_MASK) | (mc->ps & PS_CALLINC_MASK);
    tf->lbeg = mc->lbeg;
    tf->lend = mc->lend;
    tf->lcount = mc->lcount;
    tf->sar = mc->sar;
    memcpy(tf->a, mc->a, sizeof tf->a);
    uint64_t mask;
    memcpy(&mask, f->uc.sigmask, 8);
    signal_set_blocked(p, mask);
    const uint8_t *st = f->uc.uc_stack;
    uint32_t ss_sp, ss_size;
    int32_t ss_flags;
    memcpy(&ss_sp, st, 4);
    memcpy(&ss_flags, st + 4, 4);
    memcpy(&ss_size, st + 8, 4);
    signal_set_altstack(p, ss_sp, ss_size, (uint32_t)ss_flags, tf->a[1]);   /* errors ignored */
    tf->vector = 0;
    return (long)(int32_t)tf->a[2];     /* the dispatcher stores this into a2: unchanged */
}

/* Rainyday i686: a signal handler's frame, Linux's two of i386: with
   SA_SIGINFO a siginfo and a ucontext, without it a bare sigcontext; the
   x87/SSE state (FSAVE's form, then FXSAVE's or XSAVE's area) above. The
   handler returns to sa_restorer (musl gives one), else to the
   vDSO's function for it; without a vDSO either the signal kills. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "../../kmalloc.h"
#include "../../uaccess.h"
#include "../x86_64/x86.h"
#include "i686.h"
#include "asm/vdso.h"
#include "../../vdso.h"

struct sigcontext_k {
    uint32_t gs, fs, es, ds;
    uint32_t di, si, bp, sp, bx, dx, cx, ax;
    uint32_t trapno, err, ip, cs, flags, sp_at_signal, ss;
    uint32_t fpstate, oldmask, cr2;
};

struct rt_sigframe {
    uint32_t pretcode, sig, pinfo, puc;
    uint8_t info[128];
    struct {
        uint32_t flags, link, ss_sp, ss_flags, ss_size;
        struct sigcontext_k mc;
        uint32_t sigmask[2];
    } uc;
    uint8_t retcode[8];                 /* (where old kernels put code; unused) */
};

struct old_sigframe {
    uint32_t pretcode, sig;
    struct sigcontext_k mc;
    uint8_t fpstate_unused[624];
    uint32_t extramask;
    uint8_t retcode[8];
};

_Static_assert(sizeof(struct sigcontext_k) == 88, "sigcontext");
_Static_assert(__builtin_offsetof(struct rt_sigframe, uc) == 144, "rt_sigframe");
_Static_assert(__builtin_offsetof(struct old_sigframe, extramask) == 8 + 88 + 624, "sigframe");

#define UC_FP_XSTATE 1
#define FSAVE_SIZE   112                /* struct _fpstate's first part: FSAVE's words, status, magic */
#define FP_SIZE      (FSAVE_SIZE + (fpu_xfeatures ? fpu_size + 4 : 512))

/* ---- FSAVE's form of the x87 state ---- */

void i387_out(const uint8_t *fx, uint32_t w[I387_WORDS])
{
    uint16_t cw, sw, fop;
    uint32_t tag = 0;
    memcpy(&cw, fx, 2);
    memcpy(&sw, fx + 2, 2);
    memcpy(&fop, fx + 6, 2);
    int top = sw >> 11 & 7;
    for (int i = 0; i < 8; i++) {       /* each register: valid 0, zero 1, special 2, empty 3 */
        uint32_t t = 3;
        if (fx[4] >> i & 1) {
            uint64_t m;
            uint16_t e;
            const uint8_t *st = fx + 32 + 16 * ((i - top) & 7);
            memcpy(&m, st, 8);
            memcpy(&e, st + 8, 2);
            e &= 0x7FFF;
            t = e == 0x7FFF ? 2 : e == 0 ? (m ? 2 : 1) : m >> 63 ? 0 : 2;
        }
        tag |= t << 2 * i;
    }
    w[0] = 0xFFFF0000u | cw;
    w[1] = 0xFFFF0000u | sw;
    w[2] = 0xFFFF0000u | tag;
    memcpy(&w[3], fx + 8, 4);           /* the last instruction, its segment and opcode */
    uint16_t sel;
    memcpy(&sel, fx + 12, 2);
    w[4] = sel | (uint32_t)fop << 16;
    memcpy(&w[5], fx + 16, 4);          /* its operand and segment */
    memcpy(&sel, fx + 20, 2);
    w[6] = 0xFFFF0000u | sel;
    for (int i = 0; i < 8; i++)
        memcpy((uint8_t *)&w[7] + 10 * i, fx + 32 + 16 * i, 10);
}

void i387_in(uint8_t *fx, const uint32_t w[I387_WORDS])
{
    uint8_t tag = 0;
    for (int i = 0; i < 8; i++)
        if ((w[2] >> 2 * i & 3) != 3)
            tag |= (uint8_t)(1 << i);
    memcpy(fx, &w[0], 2);
    memcpy(fx + 2, &w[1], 2);
    fx[4] = tag;
    fx[5] = 0;
    uint16_t fop = (uint16_t)(w[4] >> 16 & 0x7FF);
    memcpy(fx + 6, &fop, 2);
    memcpy(fx + 8, &w[3], 4);
    memcpy(fx + 12, &w[4], 2);
    memcpy(fx + 16, &w[5], 4);
    memcpy(fx + 20, &w[6], 2);
    for (int i = 0; i < 8; i++)
        memcpy(fx + 32 + 16 * i, (const uint8_t *)&w[7] + 10 * i, 10);
}

/* ---- the frame ---- */

/* no room for the frame on the program's stack: told to signal_deliver,
   which makes it a SIGSEGV; nothing of the thread's registers is changed yet */
static void no_stack(struct proc *p, int sig)
{
    if (kprintf_ratelimit())
        kprintf("rainyday: pid %d: no stack for signal %d\n", p->pid, sig);
    p->sig_frame_failed = 1;
}

static void context_out(struct sigcontext_k *mc, const struct trapframe *tf, uint32_t fp, uint64_t back)
{
    mc->gs = tf->gs & 0xFFFF, mc->fs = tf->fs & 0xFFFF, mc->es = tf->es & 0xFFFF, mc->ds = tf->ds & 0xFFFF;
    mc->di = tf->edi, mc->si = tf->esi, mc->bp = tf->ebp, mc->sp = mc->sp_at_signal = tf->esp;
    mc->bx = tf->ebx, mc->dx = tf->edx, mc->cx = tf->ecx, mc->ax = tf->eax;
    mc->ip = tf->eip, mc->flags = tf->eflags;
    mc->cs = USER_CS;
    mc->ss = USER_DS;
    mc->trapno = tf->vector < 32 ? tf->vector : 0;
    mc->err = tf->vector < 32 ? tf->error : 0;
    mc->cr2 = tf->vector == 14 ? (uint32_t)current->arch.fault_addr : 0;
    mc->fpstate = fp;
    mc->oldmask = (uint32_t)back;
}

/* the x87/SSE state at fp: FSAVE's form (magic 0: more follows), then the
   area as saved, its software bytes and the magic after an XSAVE area */
static int fp_out(struct proc *p, uint32_t fp)
{
    uint32_t w[FSAVE_SIZE / 4];
    fpu_save(p->arch.fx);
    i387_out(p->arch.fx, w);
    w[27] = w[1] & 0xFFFF;              /* status; magic 0 */
    uint8_t sw[48];
    memset(sw, 0, sizeof sw);
    if (fpu_xfeatures) {
        uint32_t m[2] = { FP_XSTATE_MAGIC1, FSAVE_SIZE + fpu_size + 4 };
        memcpy(sw, m, 8);
        memcpy(sw + 8, &fpu_xfeatures, 8);
        memcpy(sw + 16, &fpu_size, 4);
    }
    uint32_t m2 = FP_XSTATE_MAGIC2, fx = fp + FSAVE_SIZE;
    return copy_to_user(fp, w, sizeof w) || copy_to_user(fx, p->arch.fx, fpu_size) ||
           copy_to_user(fx + 464, sw, sizeof sw) || (fpu_xfeatures && put_user(m2, fx + fpu_size));
}

void arch_signal_frame(struct proc *p, struct trapframe *tf, int sig, const struct k_sigaction *a,
                       uint64_t sp64, const struct sig_stack *uss, uint64_t back)
{
    /* (glibc gives a restorer only when there is no vDSO) */
    uint32_t restorer = a->flags & SA_RESTORER ? (uint32_t)a->restorer :
                        (uint32_t)vdso_code_at(p, a->flags & 4 ? vdso_rt_sigreturn : vdso_sigreturn);
    if (!restorer) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d: signal %d has a handler but no restorer\n", p->pid, sig);
        proc_kill_self(sig);
    }
    uint32_t sp = (uint32_t)sp64, fp, frame;
    fp = ((sp - FP_SIZE + FSAVE_SIZE) & ~63u) - FSAVE_SIZE;     /* (XSAVE's area 64-aligned) */
    if (fp_out(p, fp)) {
        no_stack(p, sig);
        return;
    }
    if (a->flags & 4) {                 /* SA_SIGINFO */
        struct rt_sigframe f;
        memset(&f, 0, sizeof f);
        frame = ((fp - sizeof f + 4) & ~15u) - 4;       /* (as if called: the argument 16-aligned) */
        f.pretcode = restorer;
        f.sig = (uint32_t)sig;
        f.pinfo = frame + __builtin_offsetof(struct rt_sigframe, info);
        f.puc = frame + __builtin_offsetof(struct rt_sigframe, uc);
        siginfo_out(sig, &p->siginfo[sig], f.info);
        f.uc.flags = fpu_xfeatures ? UC_FP_XSTATE : 0;
        f.uc.ss_sp = (uint32_t)uss->sp;
        f.uc.ss_flags = (uint32_t)uss->flags;
        f.uc.ss_size = (uint32_t)uss->size;
        context_out(&f.uc.mc, tf, fp, back);
        f.uc.sigmask[0] = (uint32_t)back;
        f.uc.sigmask[1] = (uint32_t)(back >> 32);
        if (copy_to_user(frame, &f, sizeof f)) {
            no_stack(p, sig);
            return;
        }
        tf->edx = f.pinfo;
        tf->ecx = f.puc;
    } else {
        struct old_sigframe f;
        memset(&f, 0, sizeof f);
        frame = ((fp - sizeof f + 4) & ~15u) - 4;
        f.pretcode = restorer;
        f.sig = (uint32_t)sig;
        context_out(&f.mc, tf, fp, back);
        f.extramask = (uint32_t)(back >> 32);
        if (copy_to_user(frame, &f, sizeof f)) {
            no_stack(p, sig);
            return;
        }
        tf->edx = tf->ecx = 0;
    }
    tf->eax = (uint32_t)sig;            /* (for handlers that take it in registers) */
    tf->eip = (uint32_t)a->handler;
    tf->esp = frame;
    tf->cs = USER_CS;
    tf->ss = tf->ds = tf->es = USER_DS;
    tf->eflags &= ~0x500u;              /* DF, TF */
    tf->vector = 0;                     /* not a system call's return any more */
    fpu_restore(fpu_clean);             /* the handler starts with a clean FPU */
}

/* the most a signal's frame takes (AT_MINSIGSTKSZ) */
uint64_t signal_frame_size(void)
{
    return FP_SIZE + 64 + sizeof(struct old_sigframe) + 16;
}

/* the frame's x87/SSE state back: into a buffer first, as x86-64's */
static void fp_in(struct proc *p, uint32_t fp)
{
    uint32_t w[FSAVE_SIZE / 4], fx = fp + FSAVE_SIZE;
    uint8_t *a = kmalloc(fpu_size);
    if (!a)
        proc_kill_self(SIGSEGV);
    memset(a, 0, fpu_size);
    int bad = copy_from_user(w, fp, sizeof w) != 0;
    if (!bad && w[27] >> 16 == 0) {
        bad = copy_from_user(a, fx, 512) != 0;
        uint64_t bv = 3;                /* x87 and SSE from FXSAVE's part */
        if (!bad && fpu_xfeatures) {
            uint32_t magic1, ext, xsize, magic2 = 0;
            uint64_t xf;
            memcpy(&magic1, a + 464, 4);
            memcpy(&ext, a + 468, 4);
            memcpy(&xf, a + 472, 8);
            memcpy(&xsize, a + 480, 4);
            if (magic1 == FP_XSTATE_MAGIC1 && xsize >= 576 && xsize <= fpu_size && ext == FSAVE_SIZE + xsize + 4 &&
                get_user(magic2, fx + xsize) == 0 && magic2 == FP_XSTATE_MAGIC2 &&
                copy_from_user(a + 512, fx + 512, xsize - 512) == 0) {
                memcpy(&bv, a + 512, 8);
                bv = (bv & xf) | 1;     /* (x87: FSAVE's form below has it) */
            } else {
                memset(a + 512, 0, fpu_size - 512);     /* (a copy that failed halfway) */
            }
            memset(a + 512, 0, 8);
            memcpy(a + 512, &bv, 8);
        }
    } else {
        memcpy(a, fpu_clean, fpu_size); /* (the x87 part only) */
        if (fpu_xfeatures)
            a[512] |= 1;
    }
    if (bad) {
        kfree(a);
        proc_kill_self(SIGSEGV);
    }
    i387_in(a, w);
    memcpy(p->arch.fx, a, fpu_size);
    kfree(a);
    fpu_sanitize(p->arch.fx);
    fpu_restore(p->arch.fx);
}

static uint32_t user_sel(uint32_t s) { return (s & 0xFFFF) ? (s & 0xFFFF) | 3 : 0; }

static long context_in(struct proc *p, struct trapframe *tf, const struct sigcontext_k *mc, uint64_t mask)
{
    tf->gs = user_sel(mc->gs), tf->fs = user_sel(mc->fs), tf->es = user_sel(mc->es), tf->ds = user_sel(mc->ds);
    tf->edi = mc->di, tf->esi = mc->si, tf->ebp = mc->bp, tf->esp = mc->sp;
    tf->ebx = mc->bx, tf->edx = mc->dx, tf->ecx = mc->cx, tf->eax = mc->ax;
    tf->eip = mc->ip;
    tf->eflags = (mc->flags & 0x40DD5) | 0x202;     /* arithmetic flags, TF, DF, AC; IF on */
    tf->cs = USER_CS;
    tf->ss = USER_DS;
    signal_set_blocked(p, mask);
    if (mc->fpstate)
        fp_in(p, mc->fpstate);
    tf->vector = 0;
    return (long)tf->eax;               /* entry.S stores this into eax: unchanged */
}

long sys_rt_sigreturn(struct trapframe *tf)
{
    struct rt_sigframe f;
    if (copy_from_user(&f, tf->esp - 4, sizeof f))      /* (the handler's ret took pretcode) */
        proc_kill_self(SIGSEGV);                        /* (as Linux: a bad frame) */
    long r = context_in(current, tf, &f.uc.mc, f.uc.sigmask[0] | (uint64_t)f.uc.sigmask[1] << 32);
    signal_set_altstack(current, f.uc.ss_sp, f.uc.ss_size, f.uc.ss_flags, tf->esp);     /* errors ignored */
    return r;
}

long i686_sigreturn(struct trapframe *tf)
{
    struct old_sigframe f;
    if (copy_from_user(&f, tf->esp - 8, sizeof f))      /* (and the restorer popped the signal) */
        proc_kill_self(SIGSEGV);
    return context_in(current, tf, &f.mc, f.mc.oldmask | (uint64_t)f.extramask << 32);
}

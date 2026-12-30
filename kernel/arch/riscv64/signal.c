/* Rainyday riscv64: a signal handler's frame, Linux's (arch/riscv/include/
   uapi/asm/ucontext.h, sigcontext.h): a siginfo, a ucontext with the
   interrupted registers, the floating-point ones, the vector ones if the
   program uses them (a record after the ucontext) and the signal mask. The
   handler returns to the vDSO's rt_sigreturn (there is no sa_restorer). */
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
#include "riscv.h"

struct sigcontext_k {
    reg_t regs[32];                     /* the pc, x1..x31 */
    uint64_t f[32] __attribute__((aligned(16)));                   /* the D state; the union has room for Q */
    uint32_t fcsr;
    uint8_t room[516 - 260];
    uint32_t reserved;                  /* 0 */
    uint32_t magic, size;               /* the first record after this; 0: none */
};

/* the vectors' record: from its header (above) on, its bytes are the size;
   then the next header, zeros: the end */
#define V_MAGIC 0x53465457
struct vrecord {
    reg_t vstart, vl, vtype, vcsr, vlenb;
    reg_t data;                         /* where v0..v31 are: right after this */
} __attribute__((aligned(16)));
#define V_REGS   (32UL * vlenb)
#define V_RECORD (8 + sizeof(struct vrecord) + V_REGS)
#define V_ROOM   (sizeof(struct vrecord) + V_REGS + 16)         /* past the frame, with the end and its padding */

struct ucontext_k {
    reg_t uc_flags, uc_link;
    reg_t ss_sp;
    int32_t ss_flags;
    reg_t ss_size;
    reg_t sigmask[8 / REGBYTES];
    uint8_t unused[120];                /* (room for 1024 signals) */
    struct sigcontext_k mc;
};

struct frame {
    uint8_t info[128];
    struct ucontext_k uc;
};

_Static_assert(sizeof(struct sigcontext_k) == 32 * REGBYTES + 528, "sigcontext");
_Static_assert(__builtin_offsetof(struct ucontext_k, sigmask) == 5 * REGBYTES, "ucontext");
_Static_assert(__builtin_offsetof(struct ucontext_k, mc) == (REGBYTES == 8 ? 176 : 160), "ucontext");
_Static_assert(sizeof(struct frame) % 16 == 0, "the stack's alignment");

void arch_signal_frame(struct proc *p, struct trapframe *tf, int sig, const struct k_sigaction *a,
                       uint64_t sp, const struct sig_stack *uss, uint64_t back)
{
    uint64_t handler = a->handler, restorer = vdso_code_at(p, vdso_rt_sigreturn);
    if (!restorer) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d: signal %d has a handler, but there is no vDSO to return to\n", p->pid, sig);
        proc_kill_self(sig);
    }
    int vectors = (tf->status & SR_VS) != 0;
    uint64_t fsp = (sp - sizeof(struct frame) - (vectors ? V_ROOM : 0)) & ~15UL;

    struct frame f;
    memset(&f, 0, sizeof f);
    siginfo_out(sig, &p->siginfo[sig], f.info);
    f.uc.ss_sp = (reg_t)uss->sp;
    f.uc.ss_size = (reg_t)uss->size;
    f.uc.ss_flags = uss->flags;
    memcpy(f.uc.sigmask, &back, 8);
    memcpy(f.uc.mc.regs, tf->x, sizeof f.uc.mc.regs);
    arch_thread_sync(p);
    memcpy(f.uc.mc.f, p->arch.fp->f, sizeof f.uc.mc.f);
    f.uc.mc.fcsr = p->arch.fp->fcsr;
    struct vrecord v = { 0, 0, 0, 0, 0, 0 };
    uint64_t vsp = fsp + sizeof f, end[2] = { 0, 0 };
    if (vectors) {
        memcpy(&v, p->arch.v, sizeof(struct vstate));
        v.data = (reg_t)(vsp + sizeof v);
        f.uc.mc.magic = V_MAGIC;
        f.uc.mc.size = (uint32_t)V_RECORD;
    }
    if (copy_to_user(fsp, &f, sizeof f) ||
        (vectors && (copy_to_user(vsp, &v, sizeof v) || copy_to_user(v.data, p->arch.v->v, V_REGS) ||
                     copy_to_user(v.data + V_REGS, end, sizeof end)))) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d: no stack for signal %d\n", p->pid, sig);
        p->sig_frame_failed = 1;        /* (signal_deliver makes it a SIGSEGV) */
        return;
    }
    tf->x[0] = (reg_t)handler;
    tf->x[1] = (reg_t)restorer;
    tf->x[2] = (reg_t)fsp;
    tf->x[10] = (reg_t)sig;
    tf->x[11] = (reg_t)fsp;                  /* its siginfo, its ucontext */
    tf->x[12] = (reg_t)(fsp + sizeof f.info);
    tf->vector = VEC_IRQ;               /* not a system call's return any more */
}

/* the most a signal's frame takes (AT_MINSIGSTKSZ) */
uint64_t signal_frame_size(void)
{
    return sizeof(struct frame) + 16 + (vlenb ? V_ROOM : 0);
}

long sys_rt_sigreturn(struct trapframe *tf)
{
    struct proc *p = current;
    uint64_t fsp = tf_sp(tf);
    struct ucontext_k uc;
    uint64_t mask;
    if ((fsp & 15) || copy_from_user(&uc, fsp + 128, sizeof uc))
        proc_kill_self(SIGSEGV);        /* (as Linux: a bad frame) */
    if (uc.mc.reserved)
        proc_kill_self(SIGSEGV);
    if (uc.mc.magic || uc.mc.size) {    /* the vectors, or nothing this knows */
        struct vrecord v;
        uint64_t vsp = fsp + sizeof(struct frame);
        uint32_t end[2];
        if (uc.mc.magic != V_MAGIC || !vlenb || uc.mc.size != V_RECORD || !(tf->status & SR_VS) ||
            copy_from_user(&v, vsp, sizeof v) || copy_from_user(p->arch.v->v, v.data, V_REGS) ||
            copy_from_user(end, vsp + V_RECORD - 8, sizeof end) || end[0] || end[1])
            proc_kill_self(SIGSEGV);
        v.vlenb = vlenb;
        memcpy(p->arch.v, &v, sizeof(struct vstate));
        vector_load(p);
    }
    memcpy(tf->x, uc.mc.regs, sizeof tf->x);
    memcpy(&mask, uc.sigmask, 8);
    signal_set_blocked(p, mask);
    signal_set_altstack(p, uc.ss_sp, uc.ss_size, (uint32_t)uc.ss_flags, tf_sp(tf));     /* errors ignored */
    memcpy(p->arch.fp->f, uc.mc.f, sizeof uc.mc.f);
    p->arch.fp->fcsr = uc.mc.fcsr;
    fpu_restore(p->arch.fp);
    tf->vector = VEC_IRQ;
    return (long)tf->x[10];             /* entry.S stores this into a0: unchanged */
}

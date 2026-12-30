/* Rainyday loongarch64: a signal handler's frame, Linux's (arch/loongarch/
   include/uapi/asm/ucontext.h, sigcontext.h): a siginfo, a ucontext with the
   interrupted registers and the signal mask, then records, each with a header:
   the floating-point or vector registers (one of the three kinds, the
   widest in use), and an empty header. The handler returns to the vDSO's
   rt_sigreturn (there is no sa_restorer). */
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
#include "loongarch.h"

struct ucontext_k {
    uint64_t uc_flags, uc_link;
    uint64_t ss_sp;
    int32_t ss_flags, pad;
    uint64_t ss_size;
    uint64_t sigmask;
    uint8_t unused[120];                /* (room for 1024 signals) */
    uint64_t align;
    uint64_t pc, regs[32];
    uint32_t flags, pad2;               /* bit 0: the floating-point registers were in use */
};

struct frame {
    uint8_t info[128];
    struct ucontext_k uc;
};
_Static_assert(__builtin_offsetof(struct ucontext_k, sigmask) == 40, "ucontext");
_Static_assert(__builtin_offsetof(struct ucontext_k, pc) == 176, "ucontext");
_Static_assert(sizeof(struct frame) == 128 + 176 + 272, "sigcontext");

struct head {
    uint32_t magic, size;               /* the size: to the next header */
    uint64_t pad;
};
/* a record's body: words words of each register, then fcc and fcsr */
static const struct { uint32_t magic, words, size; } kinds[4] = {
    { 0, 0, 0 },
    { 0x46505501, 1, 16 + 272 },
    { 0x53580001, 2, 16 + 528 },
    { 0x41535801, 4, 16 + 1056 },
};
#define ROOM (16 + 1056 + 16 + 32)      /* the largest, the end, the alignment */

struct body {
    uint64_t r[32 * 4];
    uint64_t tail[2];                   /* fcc, fcsr (behind the registers in use) */
};

void arch_signal_frame(struct proc *p, struct trapframe *tf, int sig, const struct k_sigaction *a,
                       uint64_t sp, const struct sig_stack *uss, uint64_t back)
{
    uint64_t handler = a->handler, restorer = vdso_code_at(p, vdso_rt_sigreturn);
    if (!restorer) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d: signal %d has a handler, but there is no vDSO to return to\n", p->pid, sig);
        proc_kill_self(sig);
    }
    arch_thread_sync(p);
    const struct fpstate *s = p->arch.fp;
    uint32_t level = s->level, w = kinds[level].words;
    uint64_t fsp = ((sp - sizeof(struct frame) - kinds[level].size - sizeof(struct head)) & ~31UL) - 16;
                                        /* (the body, 592 bytes on, is 32-aligned, the frame 16) */
    struct frame f;
    memset(&f, 0, sizeof f);
    siginfo_out(sig, &p->siginfo[sig], f.info);
    f.uc.ss_sp = uss->sp;
    f.uc.ss_size = uss->size;
    f.uc.ss_flags = uss->flags;
    f.uc.sigmask = back;
    f.uc.pc = tf->pc;
    memcpy(f.uc.regs, tf->x, sizeof f.uc.regs);
    f.uc.regs[0] = 0;
    f.uc.flags = 1;

    struct head h = { kinds[level].magic, kinds[level].size, 0 }, end = { 0, 0, 0 };
    struct body b;
    memset(&b, 0, sizeof b);
    for (uint32_t i = 0; i < 32; i++)
        for (uint32_t k = 0; k < w; k++)
            b.r[i * w + k] = s->r[i][k];
    memcpy(&b.r[32 * w], s->fcc, 8);    /* (for the widest: tail) */
    memcpy(&b.r[32 * w] + 1, &s->fcsr, 4);
    uint64_t at = fsp + sizeof f;
    if (copy_to_user(fsp, &f, sizeof f) || copy_to_user(at, &h, sizeof h) ||
        copy_to_user(at + sizeof h, &b, 32UL * w * 8 + 12) || copy_to_user(at + h.size, &end, sizeof end)) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d: no stack for signal %d\n", p->pid, sig);
        p->sig_frame_failed = 1;        /* (signal_deliver makes it a SIGSEGV) */
        return;
    }
    tf->pc = handler;
    tf->x[1] = restorer;
    tf->x[3] = fsp;
    tf->x[4] = (uint64_t)sig;
    tf->x[5] = fsp;                     /* its siginfo, its ucontext */
    tf->x[6] = fsp + sizeof f.info;
    tf->vector = VEC_IRQ;               /* not a system call's return any more */
}

/* the most a signal's frame takes (AT_MINSIGSTKSZ) */
uint64_t signal_frame_size(void)
{
    return sizeof(struct frame) + ROOM;
}

static int records_in(struct proc *p, uint64_t at)
{
    struct head h;
    struct body b;
    arch_thread_sync(p);
    for (int n = 0; n < 4; n++) {
        if (copy_from_user(&h, at, sizeof h))
            return -1;
        if (!h.magic)
            return h.size ? -1 : 0;
        int level = 1;
        while (level < 4 && kinds[level].magic != h.magic)
            level++;
        if (level > cpu_vectors || h.size < kinds[level].size - 16 || (h.size & 15) || h.size > 4096)
            return -1;
        uint32_t w = kinds[level].words;
        if (copy_from_user(&b, at + sizeof h, 32UL * w * 8 + 12))
            return -1;
        struct fpstate *s = p->arch.fp;
        for (uint32_t i = 0; i < 32; i++)
            for (uint32_t k = 0; k < 4; k++)
                s->r[i][k] = k < w ? b.r[i * w + k] : 0;
        memcpy(s->fcc, &b.r[32 * w], 8);
        memcpy(&s->fcsr, &b.r[32 * w] + 1, 4);
        if ((uint32_t)level > s->level)
            s->level = (uint32_t)level;
        at += h.size;
    }
    return -1;
}

long sys_rt_sigreturn(struct trapframe *tf)
{
    struct proc *p = current;
    uint64_t fsp = tf_sp(tf);
    struct ucontext_k uc;
    if ((fsp & 15) || copy_from_user(&uc, fsp + 128, sizeof uc) || records_in(p, fsp + sizeof(struct frame)))
        proc_kill_self(SIGSEGV);        /* (as Linux: a bad frame) */
    fpu_reload(p);
    tf->pc = uc.pc;
    memcpy(tf->x + 1, uc.regs + 1, 31 * 8);
    signal_set_blocked(p, uc.sigmask);
    signal_set_altstack(p, uc.ss_sp, uc.ss_size, (uint32_t)uc.ss_flags, tf_sp(tf));     /* errors ignored */
    tf->vector = VEC_IRQ;
    return (long)tf->x[4];              /* entry.S stores this into a0: unchanged */
}

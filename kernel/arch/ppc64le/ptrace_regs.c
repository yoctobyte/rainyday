/* Rainyday ppc64le: a stopped thread's registers as ptrace gives and takes
   them (ptrace.h): the sets Linux has here (user_pt_regs: the frame's first
   words; floating point, VMX, VSX's other halves), its older requests for the
   same, and struct user's words. */
#include <stdint.h>
#include "../../nospec.h"
#include "asm/fpu.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../ptrace.h"
#include "../../errno.h"
#include "../../lib/string.h"
#include "ppc64.h"

#define NT_PPC_VMX 0x100
#define NT_PPC_VSX 0x102
#define REGS 44                         /* words of the frame a tracer sees; the set has 48 */

void arch_ptrace_step(struct proc *q, int on)
{
    if (on)
        q->tf->msr |= MSR_SE;
    else
        q->tf->msr &= ~(uint64_t)MSR_SE;
}

void arch_ptrace_syscall(struct trapframe *tf) { (void)tf; }

/* at a call's exit a tracer sees what the program will: the frame made so (then it is final) */
static struct trapframe *shown(struct proc *q, struct trapframe *copy)
{
    *copy = *q->tf;
    if (q->pt_kind == PTS_SYSCALL_EXIT)
        syscall_result(copy);
    return copy;
}

long arch_regset_size(uint64_t type)
{
    return type == NT_PRSTATUS ? 48 * 8 : type == NT_PRFPREG ? 33 * 8 : type == NT_PPC_VMX ? 34 * 16 :
           type == NT_PPC_VSX ? 32 * 8 : -EINVAL;
}

int arch_ptrace_old(long req, uint64_t *type, int *set)
{
    static const struct { uint8_t req; uint16_t type; } old[] = {
        { 12, NT_PRSTATUS }, { 14, NT_PRFPREG }, { 0x12, NT_PPC_VMX }, { 0x16, NT_PRSTATUS }, { 0x1B, NT_PPC_VSX },
    };
    for (unsigned i = 0; i < sizeof old / sizeof old[0]; i++)
        if (req == old[i].req || req == old[i].req + 1) {
            *type = old[i].type;
            *set = req != old[i].req;
            return 1;
        }
    return 0;
}

void arch_regset_get(struct proc *q, uint64_t type, uint8_t *x)
{
    const struct fpstate *f = q->arch.fp;
    struct trapframe t;
    switch (type) {
    case NT_PRSTATUS:
        memcpy(x, shown(q, &t), REGS * 8);
        break;
    case NT_PRFPREG:
        for (int i = 0; i < 32; i++)
            memcpy(x + i * 8, &f->vsr[i][1], 8);
        memcpy(x + 256, &f->fpscr, 8);
        break;
    case NT_PPC_VMX:
        memcpy(x, f->vsr[32], 512);
        memcpy(x + 512, f->vscr, 16);
        memcpy(x + 528, &f->vrsave, 8);
        break;
    case NT_PPC_VSX:
        for (int i = 0; i < 32; i++)
            memcpy(x + i * 8, &f->vsr[i][0], 8);
    }
}

static void put_word(struct proc *q, uint64_t i, uint64_t v)
{
    if (i == 33 || (i >= 39 && i < REGS))       /* (the MSR, the CPU's reports: not a tracer's to set) */
        return;
    ((uint64_t *)q->tf)[i] = v;
}

long arch_regset_set(struct proc *q, uint64_t type, uint8_t *x, uint64_t n)
{
    struct fpstate *f = q->arch.fp;
    switch (type) {
    case NT_PRSTATUS:
        if (q->pt_kind == PTS_SYSCALL_EXIT)
            syscall_result(q->tf);
        for (uint64_t i = 0; i < REGS && (i + 1) * 8 <= n; i++) {
            uint64_t v;
            memcpy(&v, x + i * 8, 8);
            put_word(q, i, v);
        }
        if (q->pt_kind == PTS_SYSCALL_ENTRY) {
            q->orig_nr = (uint64_t)(int64_t)(int32_t)q->tf->x[0];
            q->tf->orig_r3 = q->tf->x[3];       /* (the first argument is where the program put it) */
        }
        break;
    case NT_PRFPREG:
        for (uint64_t i = 0; i < 32 && (i + 1) * 8 <= n; i++)
            memcpy(&f->vsr[i][1], x + i * 8, 8);
        if (n >= 264)
            memcpy(&f->fpscr, x + 256, 8);
        break;
    case NT_PPC_VMX:
        memcpy(f->vsr[32], x, n < 512 ? n : 512);
        if (n >= 528)
            memcpy(f->vscr, x + 512, 16);
        if (n >= 532)
            memcpy(&f->vrsave, x + 528, 4);
        break;
    case NT_PPC_VSX:
        for (uint64_t i = 0; i < 32 && (i + 1) * 8 <= n; i++)
            memcpy(&f->vsr[i][0], x + i * 8, 8);
    }
    return 0;
}

/* struct user: the registers' words, f0..f31 and the FPSCR from 48 on */
long arch_peekuser(struct proc *q, uint64_t off, uint64_t *v)
{
    struct trapframe t;
    uint64_t i = off / 8;
    if (off & 7)
        return -EIO;
    if (i < REGS)
        *v = ((const uint64_t *)shown(q, &t))[array_index_nospec(i, REGS)];     /* (0163: Spectre v1) */
    else if (i == 44)
        *v = q->arch.fp->dscr;
    else if (i >= 48 && i < 80)
        *v = q->arch.fp->vsr[array_index_nospec(i - 48, 32)][1];
    else if (i == 80)
        *v = q->arch.fp->fpscr;
    else
        return -EIO;
    return 0;
}

long arch_pokeuser(struct proc *q, uint64_t off, uint64_t v)
{
    uint64_t i = off / 8;
    if (off & 7)
        return -EIO;
    if (i < REGS) {
        if (q->pt_kind == PTS_SYSCALL_EXIT)
            syscall_result(q->tf);
        put_word(q, i, v);
        if (q->pt_kind == PTS_SYSCALL_ENTRY && i == 0)
            q->orig_nr = (uint64_t)(int64_t)(int32_t)v;
        if (q->pt_kind == PTS_SYSCALL_ENTRY && i == 3)
            q->tf->orig_r3 = v;
    } else if (i == 44) {
        q->arch.fp->dscr = v;
    } else if (i >= 48 && i < 80) {
        q->arch.fp->vsr[i - 48][1] = v;
    } else if (i == 80) {
        q->arch.fp->fpscr = v;
    } else {
        return -EIO;
    }
    return 0;
}

long arch_ptrace(struct proc *q, long req, uint64_t addr, uint64_t data, uint64_t *v, uint64_t *at)
{
    (void)q; (void)req; (void)addr; (void)data; (void)v; (void)at;
    return -EIO;
}

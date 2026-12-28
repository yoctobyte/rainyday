/* Rainyday s390x: a stopped thread's registers as ptrace gives and takes them
   (ptrace.h): Linux's register sets, and its struct user_regs_struct by
   the word or a piece at a time (PEEKUSR, PEEKUSR_AREA). */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../ptrace.h"
#include "../../errno.h"
#include "../../nospec.h"
#include "../../uaccess.h"
#include "../../lib/string.h"
#include "s390.h"

#define NT_S390_SYSTEM_CALL 0x307
#define NT_S390_VXRS_LOW    0x309
#define NT_S390_VXRS_HIGH   0x30a
#define REGS  216                       /* s390_regs: the frame's first words */
#define FPREGS 136                      /* fpc, a word of nothing, f0..f15 */

void arch_ptrace_step(struct proc *q, int on)
{
    q->tf->mask = on ? q->tf->mask | PSW_PER : q->tf->mask & ~PSW_PER;
}

/* at a system call's entry register 2 is its number, as on Linux here, and
   one written there is the call made (-1: none); its first argument is
   orig_gpr2 */
void arch_ptrace_syscall(struct trapframe *tf) { tf_set_ret(tf, (uint32_t)current->orig_nr); }

static void call_from_r2(struct proc *q)
{
    if (ptrace_at_call(q))
        q->orig_nr = (uint64_t)(int64_t)(int32_t)q->tf->x[2];
}

long arch_regset_size(uint64_t type)
{
    return type == NT_PRSTATUS ? REGS : type == NT_PRFPREG ? FPREGS : type == NT_S390_SYSTEM_CALL ? 4 :
           type == NT_S390_VXRS_LOW && cpu_vectors ? 16 * 8 : type == NT_S390_VXRS_HIGH && cpu_vectors ? 16 * 16 : -EINVAL;
}

int arch_ptrace_old(long req, uint64_t *type, int *set)
{
    (void)req; (void)type; (void)set;
    return 0;
}

void arch_regset_get(struct proc *q, uint64_t type, uint8_t *x)
{
    const struct fpstate *f = q->arch.fp;
    switch (type) {
    case NT_PRSTATUS:
        memcpy(x, q->tf, REGS);
        *(uint64_t *)x &= ~PSW_PER;
        break;
    case NT_PRFPREG:
        memset(x, 0, 8);
        memcpy(x, &f->fpc, 4);
        for (int i = 0; i < 16; i++)
            memcpy(x + 8 + i * 8, &f->v[i][0], 8);
        break;
    case NT_S390_SYSTEM_CALL: {
        uint32_t nr = tf_in_syscall(q->tf) ? q->tf->code : 0;
        memcpy(x, &nr, 4);
        break;
    }
    case NT_S390_VXRS_LOW:
        for (int i = 0; i < 16; i++)
            memcpy(x + i * 8, &f->v[i][1], 8);
        break;
    case NT_S390_VXRS_HIGH:
        memcpy(x, f->v[16], 16 * 16);
    }
}

/* (what a program may choose of its PSW: the condition code, the program mask) */
static uint64_t mask_of(const struct proc *q, uint64_t asked)
{
    return PSW_USER | (q->tf->mask & PSW_PER) | (asked & (PSW_CC | PSW_PM));
}

long arch_regset_set(struct proc *q, uint64_t type, uint8_t *x, uint64_t n)
{
    struct fpstate *f = q->arch.fp;
    uint32_t nr;
    switch (type) {
    case NT_PRSTATUS: {
        uint8_t all[REGS];
        memcpy(all, q->tf, REGS);
        memcpy(all, x, n < REGS ? n : REGS);
        *(uint64_t *)all = mask_of(q, *(uint64_t *)all);
        memcpy(q->tf, all, REGS);
        call_from_r2(q);
        return 0;
    }
    case NT_PRFPREG:
        if (n >= 4)
            memcpy(&f->fpc, x, 4), f->fpc = fpc_clean(f->fpc);
        for (uint64_t i = 0; i < 16 && 8 + (i + 1) * 8 <= n; i++)
            memcpy(&f->v[i][0], x + 8 + i * 8, 8);
        return 0;
    case NT_S390_SYSTEM_CALL:
        if (n < 4)
            return -EINVAL;
        memcpy(&nr, x, 4);
        q->tf->code = nr;               /* (the call stays register 2's, as on Linux) */
        return 0;
    case NT_S390_VXRS_LOW:
        for (uint64_t i = 0; i < 16 && (i + 1) * 8 <= n; i++)
            memcpy(&f->v[i][1], x + i * 8, 8);
        return 0;
    case NT_S390_VXRS_HIGH:
        memcpy(f->v[16], x, n < 16 * 16 ? n : 16 * 16);
        return 0;
    }
    return -EINVAL;
}

/* struct user_regs_struct: s390_regs, the floating-point ones, then a
   debugger's own (read as 0) */
#define USER_SIZE 432

long arch_peekuser(struct proc *q, uint64_t off, uint64_t *v)
{
    uint8_t b[FPREGS];
    if ((off & 7) || off >= USER_SIZE)
        return -EIO;
    off = array_index_nospec(off, USER_SIZE);
    *v = 0;
    if (off < REGS) {
        memcpy(v, (uint8_t *)q->tf + off, 8);
        if (!off)
            *v &= ~PSW_PER;
    } else if (off < REGS + FPREGS) {
        arch_regset_get(q, NT_PRFPREG, b);
        memcpy(v, b + (off - REGS), 8);
    }
    return 0;
}

long arch_pokeuser(struct proc *q, uint64_t off, uint64_t v)
{
    if ((off & 7) || off >= USER_SIZE)
        return -EIO;
    off = array_index_nospec(off, USER_SIZE);
    if (!off)
        v = mask_of(q, v);
    if (off < REGS) {
        memcpy((uint8_t *)q->tf + off, &v, 8);
        if (off == offsetof(struct trapframe, x[2]))
            call_from_r2(q);
    } else if (off == REGS)
        q->arch.fp->fpc = fpc_clean((uint32_t)(v >> 32));
    else if (off < REGS + FPREGS)
        q->arch.fp->v[(off - REGS - 8) / 8][0] = v;
    return 0;
}

#define PTRACE_PEEKUSR_AREA 0x5000
#define PTRACE_POKEUSR_AREA 0x5001

long arch_ptrace(struct proc *q, long req, uint64_t addr, uint64_t data, uint64_t *v, uint64_t *at)
{
    (void)data; (void)v; (void)at;
    struct { uint32_t len, pad; uint64_t from, mem; } a;        /* ptrace_area, at addr: in struct user, in the tracer */
    if (req != PTRACE_PEEKUSR_AREA && req != PTRACE_POKEUSR_AREA)
        return -EIO;
    if (copy_from_user(&a, addr, sizeof a))
        return -EFAULT;
    for (uint64_t i = 0; i < a.len; i += 8) {
        uint64_t w;
        long r;
        if (req == PTRACE_PEEKUSR_AREA) {
            r = arch_peekuser(q, a.from + i, &w);
            if (!r && copy_to_user(a.mem + i, &w, 8))
                r = -EFAULT;
        } else {
            r = copy_from_user(&w, a.mem + i, 8) ? -EFAULT : arch_pokeuser(q, a.from + i, w);
        }
        if (r)
            return r;
    }
    return 0;
}

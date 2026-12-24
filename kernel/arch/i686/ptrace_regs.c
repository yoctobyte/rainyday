/* Rainyday i686: a stopped thread's registers as ptrace gives and takes them
   (ptrace.h), Linux's i386 requests: user_regs_struct (17 words), the x87
   state as FSAVE has it, FXSAVE's and XSAVE's areas, the TLS segments,
   struct user. */
#include <stdint.h>
#include "../../nospec.h"
#include "asm/fpu.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../ptrace.h"
#include "../../errno.h"
#include "../../lib/string.h"
#include "i686.h"

#define PTRACE_GETREGS         12
#define PTRACE_SETREGS         13
#define PTRACE_GETFPREGS       14
#define PTRACE_SETFPREGS       15
#define PTRACE_GETFPXREGS      18
#define PTRACE_SETFPXREGS      19
#define PTRACE_GET_THREAD_AREA 25
#define PTRACE_SET_THREAD_AREA 26

#define NT_PRXFPREG   0x46e62b7f
#define NT_X86_XSTATE 0x202

#define REGS       17                   /* ebx .. gs, orig_eax, eip, cs, eflags, esp, ss */
#define TF_FLAG    0x100u
#define USER_FLAGS 0x00054DD5u          /* CF PF AF ZF SF TF DF OF NT RF AC */
#define USER_SIZE  284                  /* struct user */
#define DEBUGREG   252                  /* its u_debugreg */

void arch_ptrace_step(struct proc *q, int on)
{
    if (on)
        q->tf->eflags |= TF_FLAG;
    else
        q->tf->eflags &= ~TF_FLAG;
}

void arch_ptrace_syscall(struct trapframe *tf)
{
    tf->eax = (uint32_t)-ENOSYS;        /* what a skipped call returns, unless set */
}

long arch_regset_size(uint64_t type)
{
    switch (type) {
    case NT_PRSTATUS:   return REGS * 4;
    case NT_PRFPREG:   return I387_WORDS * 4;
    case NT_PRXFPREG:   return 512;
    case NT_X86_XSTATE: return fpu_xfeatures ? (long)fpu_size : -EINVAL;
    }
    return -EINVAL;
}

int arch_ptrace_old(long req, uint64_t *type, int *set)
{
    static const struct { uint8_t get, set; uint32_t type; } t[] = {
        { PTRACE_GETREGS, PTRACE_SETREGS, NT_PRSTATUS },
        { PTRACE_GETFPREGS, PTRACE_SETFPREGS, NT_PRFPREG },
        { PTRACE_GETFPXREGS, PTRACE_SETFPXREGS, NT_PRXFPREG },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
        if (req == t[i].get || req == t[i].set) {
            *type = t[i].type;
            *set = req == t[i].set;
            return 1;
        }
    return 0;
}

static void regs_get(struct proc *q, uint32_t *r)
{
    struct trapframe *tf = q->tf;
    memcpy(r, tf, 11 * 4);              /* ebx .. gs: the frame's order */
    for (int i = 7; i < 11; i++)
        r[i] &= 0xFFFF;
    r[11] = (uint32_t)q->orig_nr;
    r[12] = tf->eip, r[13] = USER_CS, r[14] = tf->eflags, r[15] = tf->esp, r[16] = USER_DS;
}

static long regs_set(struct proc *q, uint32_t *r)
{
    struct trapframe *tf = q->tf;
    for (int i = 7; i < 11; i++)        /* a selector: none, or one with a program's rights */
        if ((r[i] & 0xFFFF) && (r[i] & 3) != 3)
            return -EIO;
    if ((r[13] & 0xFFFF) != USER_CS || (r[16] & 0xFFFF) != USER_DS)
        return -EIO;
    memcpy(tf, r, 11 * 4);
    q->orig_nr = (uint64_t)(int64_t)(int32_t)r[11];
    tf->eip = r[12];
    tf->eflags = (tf->eflags & ~USER_FLAGS) | (r[14] & USER_FLAGS);
    tf->esp = r[15];
    return 0;
}

/* FXSAVE's part written by a debugger: MXCSR made safe; with XSAVE the
   x87 and SSE parts marked as there to be restored */
static void fpregs_set(struct proc *q)
{
    if (fpu_xfeatures)
        q->arch.fx[512] |= 3;
    fpu_sanitize(q->arch.fx);
}

void arch_regset_get(struct proc *q, uint64_t type, uint8_t *x)
{
    uint32_t r[I387_WORDS];
    switch (type) {
    case NT_PRSTATUS:
        regs_get(q, r);
        memcpy(x, r, REGS * 4);
        break;
    case NT_PRFPREG:
        i387_out(q->arch.fx, r);
        memcpy(x, r, sizeof r);
        break;
    case NT_PRXFPREG:
        memcpy(x, q->arch.fx, 512);
        break;
    default:                            /* XSAVE's image; its software bytes carry XCR0, where gdb looks */
        memcpy(x, q->arch.fx, fpu_size);
        memset(x + 464, 0, 48);
        memcpy(x + 464, &fpu_xfeatures, 8);
    }
}

long arch_regset_set(struct proc *q, uint64_t type, uint8_t *x, uint64_t n)
{
    uint32_t r[I387_WORDS];
    switch (type) {
    case NT_PRSTATUS:
        regs_get(q, r);
        memcpy(r, x, n);
        return regs_set(q, r);
    case NT_PRFPREG:
        i387_out(q->arch.fx, r);
        memcpy(r, x, n);
        i387_in(q->arch.fx, r);
        break;
    default:
        memcpy(q->arch.fx, x, n);
    }
    fpregs_set(q);
    return 0;
}

long arch_peekuser(struct proc *q, uint64_t off, uint64_t *v)
{
    uint32_t r[REGS];
    if ((off & 3) || off >= USER_SIZE)
        return -EIO;
    regs_get(q, r);
    *v = off < sizeof r ? r[array_index_nospec(off / 4, REGS)] : 0;      /* (0163: Spectre v1) */
    return 0;
}

long arch_pokeuser(struct proc *q, uint64_t off, uint64_t v)
{
    uint32_t r[REGS];
    if ((off & 3) || off >= USER_SIZE)
        return -EIO;
    if (off >= DEBUGREG && off < DEBUGREG + 32)
        return v ? -EIO : 0;            /* (no hardware breakpoints) */
    if (off >= sizeof r)
        return -EIO;
    regs_get(q, r);
    r[off / 4] = (uint32_t)v;
    return regs_set(q, r);
}

long arch_ptrace(struct proc *q, long req, uint64_t addr, uint64_t data, uint64_t *v, uint64_t *at)
{
    (void)v; (void)at;
    switch (req) {
    case PTRACE_GET_THREAD_AREA: return tls_get(q, (int)addr, data);
    case PTRACE_SET_THREAD_AREA: return tls_set(q, (int)addr, data, 0);
    }
    return -EIO;
}

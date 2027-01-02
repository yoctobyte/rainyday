/* Rainyday x86-64: a stopped thread's registers as ptrace gives and takes
   them (ptrace.h): user_regs_struct, FXSAVE's and XSAVE's areas, struct
   user. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/trap.h"
#include "asm/layout.h"
#include "../../proc.h"
#include "../../ptrace.h"
#include "../../errno.h"
#include "../../lib/string.h"
#include "../../nospec.h"

#define PTRACE_GETREGS     12
#define PTRACE_SETREGS     13
#define PTRACE_GETFPREGS   14
#define PTRACE_SETFPREGS   15
#define PTRACE_ARCH_PRCTL  30

#define NT_X86_XSTATE 0x202

#define TF_FLAG     0x100
#define USER_FLAGS  0x00254DD5          /* CF PF AF ZF SF TF DF OF NT RF AC */

void arch_ptrace_step(struct proc *q, int on)
{
    if (on)
        q->tf->rflags |= TF_FLAG;
    else
        q->tf->rflags &= ~(uint64_t)TF_FLAG;
}

void arch_ptrace_syscall(struct trapframe *tf)
{
    tf->rax = (uint64_t)-ENOSYS;        /* what a skipped call returns, unless set */
}

/* FXSAVE's part written by a debugger: MXCSR made safe; with XSAVE the
   x87 and SSE parts marked as there to be restored */
static void fpregs_set(struct proc *q)
{
    if (fpu_xfeatures) {
        uint64_t bv;
        memcpy(&bv, q->arch.fx + 512, 8);
        bv |= 3;
        memcpy(q->arch.fx + 512, &bv, 8);
    }
    fpu_sanitize(q->arch.fx);
}

/* user_regs_struct, in its order */
#define NREGS 27

static void regs_out(struct proc *q, uint64_t *r)
{
    struct trapframe *tf = q->tf;
    r[0] = tf->r15; r[1] = tf->r14; r[2] = tf->r13; r[3] = tf->r12;
    r[4] = tf->rbp; r[5] = tf->rbx; r[6] = tf->r11; r[7] = tf->r10;
    r[8] = tf->r9;  r[9] = tf->r8;  r[10] = tf->rax; r[11] = tf->rcx;
    r[12] = tf->rdx; r[13] = tf->rsi; r[14] = tf->rdi; r[15] = q->orig_nr;
    r[16] = tf->rip; r[17] = tf->cs; r[18] = tf->rflags; r[19] = tf->rsp;
    r[20] = tf->ss; r[21] = q->arch.fs_base; r[22] = q->arch.gs_base;
    r[23] = q->arch.ds; r[24] = q->arch.es; r[25] = q->arch.fs; r[26] = q->arch.gs;  /* (as switched out) */
}

static int canonical(uint64_t a)
{
    return a < 0x800000000000UL || a >= 0xFFFF800000000000UL;
}

static long reg_in(struct proc *q, int i, uint64_t v)
{
    struct trapframe *tf = q->tf;
    switch (i) {
    case 0: tf->r15 = v; break;   case 1: tf->r14 = v; break;
    case 2: tf->r13 = v; break;   case 3: tf->r12 = v; break;
    case 4: tf->rbp = v; break;   case 5: tf->rbx = v; break;
    case 6: tf->r11 = v; break;   case 7: tf->r10 = v; break;
    case 8: tf->r9 = v; break;    case 9: tf->r8 = v; break;
    case 10: tf->rax = v; break;  case 11: tf->rcx = v; break;
    case 12: tf->rdx = v; break;  case 13: tf->rsi = v; break;
    case 14: tf->rdi = v; break;  case 15: q->orig_nr = v; break;
    case 16:
        if (!canonical(v) || v >= USER_TOP || (tf->cs == USER32_CS && v > 0xFFFFFFFFUL))
            return -EIO;
        tf->rip = v;
        break;
    case 18: tf->rflags = (tf->rflags & ~(uint64_t)USER_FLAGS) | (v & USER_FLAGS); break;
    case 19: tf->rsp = v; break;
    case 21:
        if (!canonical(v) || v >= USER_TOP)
            return -EIO;
        q->arch.fs_base = v;
        break;
    case 22:
        if (!canonical(v) || v >= USER_TOP)
            return -EIO;
        q->arch.gs_base = v;
        break;
    case 17:                            /* cs: 64-bit or compat mode (0201) */
        if (v != USER_CS && (v != USER32_CS || tf->rip > 0xFFFFFFFFUL))
            return -EIO;
        tf->cs = v;
        break;
    case 20:                            /* ss: only what it is */
        if (v != USER_DS)
            return -EIO;
        break;
    default: {                          /* ds es fs gs: null, USER_DS or its own TLS slots */
        if (v > 0xFFFF || !arch_user_sel_ok(q, (uint16_t)v))
            return -EIO;
        uint16_t *sel[4] = { &q->arch.ds, &q->arch.es, &q->arch.fs, &q->arch.gs };
        *sel[i - 23] = (uint16_t)v;     /* (the tracee is stopped, switched out: loaded as it runs) */
    }
    }
    return 0;
}

static uint64_t regs_sel(struct proc *q, int i)
{
    const uint16_t s[4] = { q->arch.ds, q->arch.es, q->arch.fs, q->arch.gs };
    return s[i - 23];
}

static long regs_in(struct proc *q, const uint64_t *r)
{
    for (int i = 0; i < NREGS; i++) {
        if (i == 20 || (i == 17 && r[i] == q->tf->cs) || (i >= 23 && r[i] == regs_sel(q, i)))
            continue;                   /* selectors as they are (a set of them as read back) */
        long e = reg_in(q, i, r[i]);
        if (e < 0)
            return e;
    }
    return 0;
}

#define DEBUGREG_OFF 848                /* offsetof(struct user, u_debugreg) */

long arch_peekuser(struct proc *q, uint64_t off, uint64_t *v)
{
    if (off & 7)
        return -EIO;
    if (off < NREGS * 8) {
        uint64_t r[NREGS];
        regs_out(q, r);
        *v = r[array_index_nospec(off / 8, NREGS)];      /* (0163: Spectre v1) */
        return 0;
    }
    if (off >= DEBUGREG_OFF && off < DEBUGREG_OFF + 64) {
        *v = q->pt_dr[array_index_nospec((off - DEBUGREG_OFF) / 8, 8)];
        return 0;
    }
    if (off < 928) {                    /* sizeof(struct user) */
        *v = 0;
        return 0;
    }
    return -EIO;
}

long arch_pokeuser(struct proc *q, uint64_t off, uint64_t v)
{
    if (off & 7)
        return -EIO;
    if (off < NREGS * 8)
        return reg_in(q, (int)array_index_nospec(off / 8, NREGS), v);
    if (off >= DEBUGREG_OFF && off < DEBUGREG_OFF + 64) {
        int i = (int)array_index_nospec((off - DEBUGREG_OFF) / 8, 8);
        if (i == 7 && (v & 0xFF))
            return -EIO;                /* no hardware breakpoints here */
        if (i == 4 || i == 5)
            return -EIO;
        if (i < 4 && v >= USER_TOP - 8)
            return -EINVAL;             /* a breakpoint on a kernel address (Linux's TASK_SIZE_MAX check) */
        q->pt_dr[i] = v;
        return 0;
    }
    return -EIO;
}

/* ---- register sets ---- */

long arch_regset_size(uint64_t type)
{
    if (type == NT_X86_XSTATE)
        return fpu_xfeatures ? (long)fpu_size : -ENODEV;
    return type == NT_PRSTATUS ? NREGS * 8 : type == NT_PRFPREG ? 512 : -EINVAL;
}

int arch_ptrace_old(long req, uint64_t *type, int *set)
{
    if (req < PTRACE_GETREGS || req > PTRACE_SETFPREGS)
        return 0;
    *type = req <= PTRACE_SETREGS ? NT_PRSTATUS : NT_PRFPREG;
    *set = req == PTRACE_SETREGS || req == PTRACE_SETFPREGS;
    return 1;
}

void arch_regset_get(struct proc *q, uint64_t type, uint8_t *x)
{
    if (type == NT_PRSTATUS) {
        regs_out(q, (uint64_t *)x);
    } else if (type == NT_PRFPREG) {
        memcpy(x, q->arch.fx, 512);
    } else {
        /* XSAVE's image; its software bytes carry XCR0, where gdb looks */
        memcpy(x, q->arch.fx, fpu_size);
        memset(x + 464, 0, 48);
        memcpy(x + 464, &fpu_xfeatures, 8);
    }
}

long arch_regset_set(struct proc *q, uint64_t type, uint8_t *x, uint64_t n)
{
    if (type == NT_PRSTATUS) {
        uint64_t cur[NREGS];
        regs_out(q, cur);
        memcpy(cur, x, n);
        return regs_in(q, cur);
    }
    if (type == NT_X86_XSTATE) {
        if (n < 576)
            return -EINVAL;
        memcpy(q->arch.fx, x, n);
        fpu_sanitize(q->arch.fx);
        return 0;
    }
    memcpy(q->arch.fx, x, n);
    fpregs_set(q);
    return 0;
}

long arch_ptrace(struct proc *q, long req, uint64_t addr, uint64_t data, uint64_t *v, uint64_t *at)
{
    if (req != PTRACE_ARCH_PRCTL)
        return -EIO;
    if (data == 0x1003 || data == 0x1004) {     /* ARCH_GET_FS, ARCH_GET_GS */
        *v = data == 0x1003 ? q->arch.fs_base : q->arch.gs_base;
        *at = addr;
        return 0;
    }
    if (data == 0x1002 || data == 0x1001)       /* ARCH_SET_FS, ARCH_SET_GS */
        return reg_in(q, data == 0x1002 ? 21 : 22, addr);
    return -EINVAL;
}

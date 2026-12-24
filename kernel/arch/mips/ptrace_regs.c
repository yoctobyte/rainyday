/* Rainyday mips: a stopped thread's registers as ptrace gives and takes them
   (ptrace.h), Linux's numbers here: PTRACE_GETREGS's 38 registers of 64 bits,
   a core file's set (NT_PRSTATUS: 45 words), the floating-point ones,
   PEEKUSER by a register's number, the TLS pointer. No single step in the
   CPU, no watchpoints. */
#include <stdint.h>
#include "../../nospec.h"
#include "asm/fpu.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../ptrace.h"
#include "../../errno.h"
#include "../../lib/string.h"
#include "mips.h"

#define PTRACE_GETREGS         12
#define PTRACE_SETREGS         13
#define PTRACE_GETFPREGS       14
#define PTRACE_SETFPREGS       15
#define PTRACE_GET_THREAD_AREA 25

#define NT_PRFPREG 2
#define NT_WIDE    0x10000              /* (GETREGS's form: no regset's number) */
#define GREGS      45                   /* 6 words unused, r0.., lo, hi, pc, address, status, cause, one unused */

uint32_t fpu_id(void);                  /* entry.S */

void arch_ptrace_step(struct proc *q, int on) { (void)q; (void)on; }
void arch_ptrace_syscall(struct trapframe *tf) { (void)tf; }    /* (v0 is the call's number there) */

long arch_regset_size(uint64_t type)
{
    switch (type) {
    case NT_PRSTATUS: return GREGS * 4;
    case NT_PRFPREG:  return 33 * 8;
    case NT_WIDE:     return 38 * 8;
    }
    return -EINVAL;
}

int arch_ptrace_old(long req, uint64_t *type, int *set)
{
    if (req < PTRACE_GETREGS || req > PTRACE_SETFPREGS)
        return 0;
    *type = req < PTRACE_GETFPREGS ? NT_WIDE : NT_PRFPREG;
    *set = req & 1;
    return 1;
}

static void regs_get(struct proc *q, uint32_t *r)
{
    memcpy(r, q->tf->x, 32 * 4);
    r[32] = q->tf->lo, r[33] = q->tf->hi, r[34] = q->tf->pc;
    r[35] = q->tf->addr, r[36] = q->tf->status, r[37] = q->tf->cause;
}

static void regs_set(struct proc *q, const uint32_t *r)         /* (the last three are the CPU's own) */
{
    struct trapframe *tf = q->tf;
    if (tf->pc != r[34])
        tf->cause &= ~CAUSE_BD;
    memcpy(tf->x + 1, r + 1, 31 * 4);
    tf->lo = r[32], tf->hi = r[33], tf->pc = r[34];
    if (q->pt_kind == PTS_SYSCALL_ENTRY)        /* (the call takes its number and fourth argument from there) */
        tf->orig_a3 = tf->x[7], q->orig_nr = (uint64_t)(int64_t)(int32_t)tf->x[2];
}

void arch_regset_get(struct proc *q, uint64_t type, uint8_t *x)
{
    uint32_t r[38];
    memset(x, 0, (size_t)arch_regset_size(type));
    if (type == NT_PRFPREG) {
        uint32_t c[2] = { q->arch.fp->fcsr, fpu_there ? fpu_id() : 0 };
        for (int i = 0; i < 16; i++)
            memcpy(x + 16 * i, &q->arch.fp->d[i], 8);
        memcpy(x + 256, c, 8);
        return;
    }
    regs_get(q, r);
    if (type == NT_PRSTATUS)
        memcpy(x + 6 * 4, r, sizeof r);
    else
        for (int i = 0; i < 38; i++) {
            int64_t v = (int32_t)r[i];
            memcpy(x + 8 * i, &v, 8);
        }
}

long arch_regset_set(struct proc *q, uint64_t type, uint8_t *x, uint64_t n)
{
    uint32_t r[38];
    uint8_t b[38 * 8];
    if (n > sizeof b)
        return -EINVAL;
    arch_regset_get(q, type, b);
    memcpy(b, x, n);
    if (type == NT_PRFPREG) {
        for (int i = 0; i < 16; i++)
            memcpy(&q->arch.fp->d[i], b + 16 * i, 8);
        memcpy(&q->arch.fp->fcsr, b + 256, 4);
        q->arch.fp->fcsr &= ~0x3F000u;  /* (a cause set would trap at the load) */
        return 0;
    }
    if (type == NT_PRSTATUS)
        memcpy(r, b + 6 * 4, sizeof r);
    else
        for (int i = 0; i < 38; i++)
            memcpy(&r[i], b + 8 * i + 4, 4);
    regs_set(q, r);
    return 0;
}

/* a register's number in struct user: 0 on the 32, 32 on the FPU's, then these */
static int place(uint64_t n)
{
    switch (n) {
    case 64: return 34;                 /* PC */
    case 65: return 37;                 /* CAUSE */
    case 66: return 35;                 /* BADVADDR */
    case 67: return 33;                 /* MMHI */
    case 68: return 32;                 /* MMLO */
    }
    return n < 32 ? (int)array_index_nospec(n, 32) : -1;     /* (0163: Spectre v1) */
}

long arch_peekuser(struct proc *q, uint64_t n, uint64_t *v)
{
    uint32_t r[38];
    regs_get(q, r);
    if (place(n) >= 0)
        *v = r[place(n)];
    else if (n >= 32 && n < 64)
        *v = (uint32_t)(q->arch.fp->d[array_index_nospec((n - 32) / 2, 16)] >> (n & 1 ? 32 : 0));
    else if (n == 69)
        *v = q->arch.fp->fcsr;
    else if (n == 70)
        *v = fpu_there ? fpu_id() : 0;
    else
        return -EIO;
    return 0;
}

long arch_pokeuser(struct proc *q, uint64_t n, uint64_t v)
{
    uint32_t r[38];
    regs_get(q, r);
    if (place(n) >= 0 && place(n) < 35) {
        r[place(n)] = (uint32_t)v;
        regs_set(q, r);
    } else if (n >= 32 && n < 64) {
        uint64_t *d = &q->arch.fp->d[(n - 32) / 2];
        *d = n & 1 ? (*d & 0xFFFFFFFFu) | v << 32 : (*d >> 32 << 32) | (uint32_t)v;
    } else if (n == 69) {
        q->arch.fp->fcsr = (uint32_t)v & ~0x3F000u;
    } else {
        return -EIO;
    }
    return 0;
}

long arch_ptrace(struct proc *q, long req, uint64_t addr, uint64_t data, uint64_t *v, uint64_t *at)
{
    (void)addr;
    if (req != PTRACE_GET_THREAD_AREA)
        return -EIO;
    *v = q->arch.tls;
    *at = data;
    return 0;
}

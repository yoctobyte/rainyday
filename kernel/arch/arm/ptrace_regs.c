/* Rainyday arm: a stopped thread's registers as ptrace gives and takes them
   (ptrace.h), Linux's ARM requests: the 18 registers (GETREGS, PEEKUSER, the
   set NT_PRSTATUS), the VFP ones (GETVFPREGS, NT_ARM_VFP), the TLS pointer,
   the system call's number (SET_SYSCALL). No single step in the CPU (Linux
   has none there either: EIO), no FPA, no hardware breakpoints. */
#include <stdint.h>
#include "../../nospec.h"
#include "asm/fpu.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../ptrace.h"
#include "../../errno.h"
#include "../../lib/string.h"

#define PTRACE_GETREGS         12
#define PTRACE_SETREGS         13
#define PTRACE_GET_THREAD_AREA 22
#define PTRACE_SET_SYSCALL     23
#define PTRACE_GETVFPREGS      27
#define PTRACE_SETVFPREGS      28

#define NT_ARM_VFP  0x400
#define REGS        18                  /* r0..r15, cpsr, orig_r0 */
#define VFP_SIZE    (32 * 8 + 4)        /* d0..d31, fpscr */
#define USER_SIZE   296                 /* struct user: past the registers all zeros */

void arch_ptrace_step(struct proc *q, int on) { (void)q; (void)on; }

void arch_ptrace_syscall(struct trapframe *tf)
{
    (void)tf;                           /* (r0 is its first argument there) */
}

long arch_regset_size(uint64_t type)
{
    switch (type) {
    case NT_PRSTATUS: return REGS * 4;
    case NT_ARM_VFP:  return VFP_SIZE;
    }
    return -EINVAL;
}

int arch_ptrace_old(long req, uint64_t *type, int *set)
{
    switch (req) {
    case PTRACE_GETREGS:    *type = NT_PRSTATUS, *set = 0; return 1;
    case PTRACE_SETREGS:    *type = NT_PRSTATUS, *set = 1; return 1;
    case PTRACE_GETVFPREGS: *type = NT_ARM_VFP, *set = 0; return 1;
    case PTRACE_SETVFPREGS: *type = NT_ARM_VFP, *set = 1; return 1;
    }
    return 0;
}

static void regs_get(struct proc *q, uint32_t *r)
{
    memcpy(r, q->tf->r, 17 * 4);        /* r0..r12, sp, lr, pc, cpsr: the frame's order */
    r[17] = q->tf->orig_r0;
}

static long regs_set(struct proc *q, const uint32_t *r)
{
    struct trapframe *tf = q->tf;
    if ((r[16] & 0x1F) != PSR_USR)      /* not a program's mode */
        return -EINVAL;
    memcpy(tf->r, r, 16 * 4);
    tf->cpsr = (r[16] & PSR_USER) | PSR_USR;
    /* (at a call's entry the call takes its first argument from r0) */
    tf->orig_r0 = q->pt_kind == PTS_SYSCALL_ENTRY ? r[0] : r[17];
    return 0;
}

void arch_regset_get(struct proc *q, uint64_t type, uint8_t *x)
{
    uint32_t r[REGS];
    if (type == NT_PRSTATUS) {
        regs_get(q, r);
        memcpy(x, r, sizeof r);
    } else {
        memcpy(x, q->arch.fp, VFP_SIZE);
    }
}

long arch_regset_set(struct proc *q, uint64_t type, uint8_t *x, uint64_t n)
{
    uint32_t r[REGS];
    if (type == NT_PRSTATUS) {
        regs_get(q, r);
        memcpy(r, x, n);
        return regs_set(q, r);
    }
    memcpy(q->arch.fp, x, n);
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
    if (off >= sizeof r)
        return 0;                       /* (taken and dropped, as Linux) */
    regs_get(q, r);
    r[off / 4] = (uint32_t)v;
    return regs_set(q, r);
}

long arch_ptrace(struct proc *q, long req, uint64_t addr, uint64_t data, uint64_t *v, uint64_t *at)
{
    (void)addr;
    switch (req) {
    case PTRACE_GET_THREAD_AREA:
        *v = q->arch.tls;
        *at = data;
        return 0;
    case PTRACE_SET_SYSCALL:
        q->orig_nr = (uint64_t)(int64_t)(int32_t)data;
        return 0;
    }
    return -EIO;
}

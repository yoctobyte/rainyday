/* Rainyday i686: a thread's state besides its registers: the FPU area (in its
   kernel-stack block) and its TLS segments; the calls only i386 has. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/thread.h"
#include "asm/trap.h"
#include "asm/unistd.h"
#include "../../nospec.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../common/old32.h"
#include "../../lib/string.h"
#include "../../uaccess.h"
#include "i686.h"

uint64_t arch_thread_extra(void)
{
    return fpu_size + 64;               /* the area and its alignment */
}

void arch_thread_init(struct proc *p, uint8_t *block)
{
    p->arch.fx = (uint8_t *)(((uintptr_t)block + 63) & ~63UL);
    memcpy(p->arch.fx, fpu_clean, fpu_size);
}

void arch_switch_in(struct proc *p)
{
    fpu_restore(p->arch.fx);
    cpu_load_tls(p->arch.tls);
}

void arch_switch_out(struct proc *p)
{
    fpu_save(p->arch.fx);
}

void arch_thread_exec(struct proc *p)
{
    memset(p->arch.tls, 0, sizeof p->arch.tls);
    cpu_load_tls(p->arch.tls);
    fpu_restore(fpu_clean);
}

void arch_thread_sync(struct proc *p)
{
    fpu_save(p->arch.fx);
}

/* below tf: swtch's return address and four zeros for its callee-saved pops */
uint64_t arch_initial_ctx(struct trapframe *tf)
{
    uint32_t *sp = (uint32_t *)tf;
    *--sp = (uint32_t)(uintptr_t)fork_trampoline;
    for (int i = 0; i < 4; i++)
        *--sp = 0;
    return (uint32_t)(uintptr_t)sp;
}

/* ---- TLS segments: struct user_desc { entry_number, base, limit, flags } ---- */

#define D_32BIT       0x01
#define D_CONTENTS(f) ((f) >> 1 & 3)    /* 0 data, 1 a stack (grows down), 2 and 3 code */
#define D_READ_ONLY   0x08
#define D_PAGES       0x10
#define D_NOT_PRESENT 0x20
#define D_USEABLE     0x40
#define D_EMPTY       (D_READ_ONLY | D_NOT_PRESENT)

/* the descriptor u says; 0: none, -EINVAL: not one a program may have (as
   Linux: 32-bit data segments only) */
static int desc_make(const uint32_t u[4], uint64_t *d)
{
    uint32_t base = u[1], limit = u[2], f = u[3] & 0x7F;
    *d = 0;
    if ((!base && !limit && f == D_EMPTY) || (!base && !limit && !f))
        return 0;
    if (!(f & D_32BIT) || D_CONTENTS(f) > 1 || (f & D_NOT_PRESENT))
        return -EINVAL;
    uint32_t access = 0xF1 | (f & D_READ_ONLY ? 0 : 2) | D_CONTENTS(f) << 2;    /* present, DPL 3, accessed */
    uint32_t more = 4 | (f & D_PAGES ? 8 : 0) | (f & D_USEABLE ? 1 : 0);
    *d = (limit & 0xFFFF) | (uint64_t)(base & 0xFFFFFF) << 16 | (uint64_t)access << 40 |
         (uint64_t)(limit >> 16 & 0xF) << 48 | (uint64_t)more << 52 | (uint64_t)(base >> 24) << 56;
    return 0;
}

static void desc_read(uint64_t d, uint32_t u[4])
{
    u[1] = (uint32_t)(d >> 16 & 0xFFFFFF) | (uint32_t)(d >> 56) << 24;
    u[2] = (uint32_t)(d & 0xFFFF) | (uint32_t)(d >> 48 & 0xF) << 16;
    u[3] = !d ? D_EMPTY : (uint32_t)((d >> 54 & 1) | (d >> 42 & 3) << 1 | (d >> 41 & 1 ? 0 : D_READ_ONLY) |
                                     (d >> 55 & 1 ? D_PAGES : 0) | (d >> 52 & 1 ? D_USEABLE : 0));
}

/* q's entry idx (-1: the one u names) set; any: entry -1 takes a free one */
long tls_set(struct proc *q, int idx, uint64_t uaddr, int any)
{
    uint32_t u[4];
    uint64_t d;
    if (copy_from_user(u, uaddr, sizeof u))
        return -EFAULT;
    if (desc_make(u, &d) < 0)
        return -EINVAL;
    if (idx < 0)
        idx = (int)u[0];
    if (idx == -1 && any) {
        for (idx = 0; idx < 3 && q->arch.tls[idx]; idx++)
            ;
        if (idx == 3)
            return -ESRCH;
        idx += GDT_TLS;
        if (copy_to_user(uaddr, &idx, 4))
            return -EFAULT;
    }
    if (idx < GDT_TLS || idx >= GDT_TLS + 3)
        return -EINVAL;
    q->arch.tls[array_index_nospec(idx - GDT_TLS, 3)] = d;     /* (0163: Spectre v1) */
    if (q == current)
        cpu_load_tls(q->arch.tls);
    return 0;
}

long tls_get(struct proc *q, int idx, uint64_t uaddr)
{
    uint32_t u[4];
    if (idx < 0 && copy_from_user(&idx, uaddr, 4))
        return -EFAULT;
    if (idx < GDT_TLS || idx >= GDT_TLS + 3)
        return -EINVAL;
    u[0] = (uint32_t)idx;
    desc_read(q->arch.tls[array_index_nospec(idx - GDT_TLS, 3)], u);
    return copy_to_user(uaddr, u, sizeof u) ? -EFAULT : 0;
}

int arch_tls_ok(uint64_t tls)           /* (looked at before the thread is made; read again then) */
{
    uint32_t u[4];
    uint64_t d;
    return copy_from_user(u, tls, sizeof u) == 0 && desc_make(u, &d) == 0 && u[0] >= GDT_TLS && u[0] < GDT_TLS + 3;
}

void arch_thread_fork(struct proc *c, struct proc *p, int settls, uint64_t tls)
{
    fpu_save(p->arch.fx);
    memcpy(c->arch.fx, p->arch.fx, fpu_size);
    memcpy(c->arch.tls, p->arch.tls, sizeof c->arch.tls);
    if (settls)
        tls_set(c, -1, tls, 0);
}

long arch_dispatch(struct trapframe *tf)
{
    switch (tf->eax) {
    case __NR_sigreturn:
        return i686_sigreturn(tf);
    case __NR_set_thread_area:
        return tls_set(current, -1, tf->ebx, 1);
    case __NR_get_thread_area:
        return tls_get(current, -1, tf->ebx);
    case __NR_iopl: case __NR_ioperm:
        return -EPERM;                  /* (as x86-64's) */
    }
    return old32_call(tf, tf->eax);
}

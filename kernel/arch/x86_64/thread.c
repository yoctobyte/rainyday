/* Rainyday x86-64: a thread's state besides its registers: the FPU area
   (in its kernel-stack block) and the FS and GS bases; arch_prctl. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/cpu.h"
#include "asm/thread.h"
#include "asm/trap.h"
#include "asm/unistd.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../lib/string.h"
#include "../../uaccess.h"
#include "asm/layout.h"
#include "asm/smp.h"
#include "../../nospec.h"
#include "x86.h"

void cpu_load_tls(const uint64_t tls[3]);

#define get_sel(r) ({ uint16_t v_; __asm__ volatile ("mov %%" r ", %0" : "=r"(v_)); v_; })
#define put_sel(r, v) __asm__ volatile ("mov %0, %%" r : : "r"((uint16_t)(v)))

/* a data selector a thread may have loaded: null, USER_DS, or one of its
   own TLS slots that holds a descriptor (a selector the CPU would refuse
   is never loaded here: that would fault in the kernel) */
int arch_user_sel_ok(const struct proc *p, uint16_t sel)
{
    if (sel < 4)
        return 1;
    if (sel == USER_DS)
        return 1;
    unsigned i = sel >> 3;
    return (sel & 7) == 3 && i >= GDT_TLS && i < GDT_TLS + 3 && (p->arch.tls[i - GDT_TLS] & (1ULL << 47));
}

static uint16_t sel_or_null(const struct proc *p, uint16_t sel)
{
    return arch_user_sel_ok(p, sel) ? sel : 0;
}

uint64_t arch_thread_extra(void)
{
    return fpu_size + 64;               /* the area and its alignment */
}

void arch_thread_init(struct proc *p, uint8_t *block)
{
    p->arch.fx = (uint8_t *)(((uint64_t)block + 63) & ~63UL);
    memcpy(p->arch.fx, fpu_clean, fpu_size);
}

void arch_switch_in(struct proc *p)
{
    fpu_restore(p->arch.fx);
    cpu_ibpb_switch(p);                 /* (0163: Spectre v2) */
    cpu_load_tls(p->arch.tls);
    /* its selectors (loading one loads its base: the bases after them).
       The kernel's own code uses none of these four */
    if (get_sel("ds") != p->arch.ds) put_sel("ds", sel_or_null(p, p->arch.ds));
    if (get_sel("es") != p->arch.es) put_sel("es", sel_or_null(p, p->arch.es));
    if (p->arch.fs || get_sel("fs")) put_sel("fs", sel_or_null(p, p->arch.fs));
    if (p->arch.gs || get_sel("gs")) put_sel("gs", sel_or_null(p, p->arch.gs));
    cpu_set_fs_base(p->arch.fs_base);
    cpu_set_gs_base(p->arch.gs_base);
}

void arch_switch_out(struct proc *p)
{
    fpu_save(p->arch.fx);
    p->arch.fs_base = cpu_fs_base();
    p->arch.gs_base = cpu_gs_base();
    p->arch.ds = get_sel("ds");
    p->arch.es = get_sel("es");
    p->arch.fs = get_sel("fs");
    p->arch.gs = get_sel("gs");
}

void arch_thread_fork(struct proc *c, struct proc *p, int settls, uint64_t tls)
{
    fpu_save(p->arch.fx);
    memcpy(c->arch.fx, p->arch.fx, fpu_size);
    c->arch.fs_base = settls ? tls : cpu_fs_base();
    c->arch.gs_base = cpu_gs_base();
    memcpy(c->arch.tls, p->arch.tls, sizeof c->arch.tls);  /* (as Linux: a thread or a child has the same) */
    c->arch.ds = get_sel("ds");
    c->arch.es = get_sel("es");
    c->arch.fs = settls ? 0 : get_sel("fs");    /* (CLONE_SETTLS: a 64-bit FS base, no selector) */
    c->arch.gs = get_sel("gs");
}

void arch_thread_exec(struct proc *p)
{
    p->arch.fs_base = p->arch.gs_base = 0;
    memset(p->arch.tls, 0, sizeof p->arch.tls);
    p->arch.ds = p->arch.es = p->arch.fs = p->arch.gs = 0;
    cpu_load_tls(p->arch.tls);
    put_sel("ds", 0);
    put_sel("es", 0);
    put_sel("fs", 0);
    put_sel("gs", 0);
    cpu_set_fs_base(0);
    cpu_set_gs_base(0);
    fpu_restore(fpu_clean);
}

void arch_thread_sync(struct proc *p)
{
    fpu_save(p->arch.fx);
}

/* below tf: swtch's return address and six zeros for its callee-saved pops */
uint64_t arch_initial_ctx(struct trapframe *tf)
{
    uint64_t *sp = (uint64_t *)tf;
    *--sp = (uint64_t)fork_trampoline;
    for (int i = 0; i < 6; i++)
        *--sp = 0;
    return (uint64_t)sp;
}

#define ARCH_SET_GS 0x1001
#define ARCH_SET_FS 0x1002
#define ARCH_GET_FS 0x1003
#define ARCH_GET_GS 0x1004

static long sys_arch_prctl(int code, unsigned long addr)
{
    switch (code) {
    case ARCH_SET_FS:                   /* (a non-canonical base faults in wrmsr) */
        if (addr >= USER_TOP) return -EPERM;
        cpu_set_fs_base(addr); return 0;
    case ARCH_SET_GS:
        if (addr >= USER_TOP) return -EPERM;
        cpu_set_gs_base(addr); return 0;
    case ARCH_GET_FS: {
        uint64_t v = cpu_fs_base();
        return put_user(v, addr);
    }
    case ARCH_GET_GS: {
        uint64_t v = cpu_gs_base();
        return put_user(v, addr);
    }
    case 0x1011:                        /* ARCH_GET_CPUID: cpuid allowed (always: no faulting) */
        return 1;
    case 0x1012:                        /* ARCH_SET_CPUID: needs CPUID faulting, not used here */
        return -ENODEV;
    }
    return -EINVAL;
}

/* set_thread_area and get_thread_area (205, 211), as x86-64 Linux has
   them (0201: NOT gives each 32-bit thread its TEB32's selector). Three
   slots, at GDT_TLS (not Linux's 12): entry_number -1 picks a free one and
   says which. Data segments only, DPL 3: no code, no system descriptor.
   A base is 32 bits: in either mode no reach past 4 GiB. */
struct user_desc_k {
    uint32_t entry_number, base_addr, limit, flags;
    /* flags: seg_32bit 0, contents 1-2, read_exec_only 3, limit_in_pages 4,
       seg_not_present 5, useable 6, lm 7 */
};

static int tls_empty(const struct user_desc_k *u)
{
    /* Linux's LDT_empty (and an all-zero one): the slot is cleared */
    uint32_t f = u->flags & 0xFF;
    return (u->base_addr == 0 && u->limit == 0 && (f == 0 || f == ((1u << 3) | (1u << 5))));
}

static long sys_set_thread_area(unsigned long uaddr)
{
    struct proc *p = current;
    struct user_desc_k u;
    if (copy_from_user(&u, uaddr, sizeof u))
        return -EFAULT;
    int idx = (int)u.entry_number;
    if (idx == -1) {
        for (int k = 0; k < 3 && idx == -1; k++)
            if (!p->arch.tls[k])
                idx = GDT_TLS + k;
        if (idx == -1)
            return -ESRCH;
        uint32_t n = (uint32_t)idx;
        if (put_user(n, uaddr))
            return -EFAULT;
    }
    if (idx < GDT_TLS || idx >= GDT_TLS + 3)
        return -EINVAL;
    idx = GDT_TLS + (int)array_index_nospec((unsigned)(idx - GDT_TLS), 3);     /* (0163) */
    uint64_t d = 0;
    if (!tls_empty(&u)) {
        uint32_t f = u.flags, contents = (f >> 1) & 3;
        if (contents >= 2 || (f & (1u << 7)))
            return -EINVAL;             /* code (2, 3) or a long-mode one: not here */
        uint64_t base = u.base_addr, limit = u.limit & 0xFFFFF;
        uint64_t lo = ((base & 0xFFFF) << 16) | (limit & 0xFFFF);
        uint64_t hi = (base & 0xFF000000) | ((base >> 16) & 0xFF) | (limit & 0xF0000) |
                      ((uint64_t)(((f >> 3) & 1) ^ 1) << 9) | ((uint64_t)contents << 10) |
                      (1ULL << 8) |     /* (accessed: the CPU need not write the GDT) */
                      (1ULL << 12) | (3ULL << 13) |     /* code or data, DPL 3 */
                      ((uint64_t)(((f >> 5) & 1) ^ 1) << 15) | ((uint64_t)((f >> 6) & 1) << 20) |
                      ((uint64_t)(f & 1) << 22) | ((uint64_t)((f >> 4) & 1) << 23);
        d = lo | (hi << 32);
    }
    /* a selector of this thread's that used the slot: loaded again below
       as the new descriptor, or null if the slot is empty now */
    p->arch.tls[idx - GDT_TLS] = d;
    cpu_load_tls(p->arch.tls);
    uint16_t sel = (uint16_t)((idx << 3) | 3);
    if (get_sel("fs") == sel) {
        uint64_t b = cpu_fs_base();
        put_sel("fs", d ? sel : 0);
        if (!d)
            cpu_set_fs_base(b);
    }
    if (get_sel("gs") == sel) {
        uint64_t b = cpu_gs_base();
        put_sel("gs", d ? sel : 0);
        if (!d)
            cpu_set_gs_base(b);
    }
    if (get_sel("ds") == sel) put_sel("ds", d ? sel : 0);
    if (get_sel("es") == sel) put_sel("es", d ? sel : 0);
    return 0;
}

static long sys_get_thread_area(unsigned long uaddr)
{
    struct proc *p = current;
    struct user_desc_k u;
    if (get_user(u.entry_number, uaddr))
        return -EFAULT;
    int idx = (int)u.entry_number;
    if (idx < GDT_TLS || idx >= GDT_TLS + 3)
        return -EINVAL;
    idx = GDT_TLS + (int)array_index_nospec((unsigned)(idx - GDT_TLS), 3);     /* (0163) */
    uint64_t d = p->arch.tls[idx - GDT_TLS];
    uint32_t lo = (uint32_t)d, hi = (uint32_t)(d >> 32);
    u.base_addr = (lo >> 16) | ((hi & 0xFF) << 16) | (hi & 0xFF000000);
    u.limit = (lo & 0xFFFF) | (hi & 0xF0000);
    u.flags = ((hi >> 22) & 1) | (((hi >> 10) & 3) << 1) | ((((hi >> 9) & 1) ^ 1) << 3) |
              (((hi >> 23) & 1) << 4) | ((((hi >> 15) & 1) ^ 1) << 5) | (((hi >> 20) & 1) << 6) |
              (((hi >> 21) & 1) << 7);
    return copy_to_user(uaddr, &u, sizeof u) ? -EFAULT : 0;
}

long arch_dispatch_args(struct trapframe *tf, uint64_t nr, const uint64_t a[6])
{
    (void)tf;
    if (nr == __NR_arch_prctl)
        return sys_arch_prctl((int)a[0], a[1]);
    if (nr == __NR_set_thread_area)
        return sys_set_thread_area(a[0]);
    if (nr == __NR_get_thread_area)
        return sys_get_thread_area(a[0]);
    /* I/O ports straight to a process: never here (a driver gets its
       device's ports through the gate, VFIO); EPERM, as Linux in
       lockdown, so SANE's parallel-port probes and the like fall back */
    if (nr == __NR_iopl || nr == __NR_ioperm)
        return -EPERM;
    return -ENOSYS;
}

long arch_dispatch(struct trapframe *tf)
{
    uint64_t a[6];
    for (int i = 0; i < 6; i++)
        a[i] = tf_arg(tf, i);
    return arch_dispatch_args(tf, tf_nr(tf), a);
}

/* Rainyday x86-64: /dev/kvm's local APIC (ticket 0166, step 3): QEMU's
   kernel-irqchip=split. Each vCPU's xAPIC lives here; the IOAPIC and the
   PIC stay in the VMM, which sends their interrupts as MSIs (KVM_SIGNAL_MSI,
   irqfds over MSI routes) and the PIC's through KVM_INTERRUPT (LINT0 in
   ExtINT mode). An EOI of a level-triggered vector exits to the VMM
   (KVM_EXIT_IOAPIC_EOI), whose IOAPIC then looks at its line again.

   What a guest reaches: its registers by MMIO at its APIC base (a page no
   memory slot holds: the EPT never maps it, each access exits and is
   decoded); IPIs to its own VM's vCPUs; the timer, at 1 GHz as KVM's bus
   (APIC_BUS_CYCLE_NS 1), its expiry by the VMX-preemption timer while the
   guest runs and by a timed sleep in HLT. No x2APIC (not in the guest's
   CPUID), no TSC-deadline mode, no APIC virtualization.

   Delivered interrupts are kept in the IRR and taken at entry by
   priority (PPR), as the hardware does. Everything here runs under the
   big lock; an irqfd signalled without it (a device's interrupt handler)
   is marked and delivered by a deferred pass. */
#include <stdint.h>
#include "kvm_x86.h"
#include "../../fs.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../uaccess.h"
#include "../../lib/string.h"
#include "asm/smp.h"

#define APIC_ID     0x20
#define APIC_VER    0x30
#define APIC_TPR    0x80
#define APIC_APR    0x90
#define APIC_PPR    0xA0
#define APIC_EOI    0xB0
#define APIC_RRD    0xC0
#define APIC_LDR    0xD0
#define APIC_DFR    0xE0
#define APIC_SVR    0xF0
#define APIC_ISR    0x100
#define APIC_TMR    0x180
#define APIC_IRR    0x200
#define APIC_ESR    0x280
#define APIC_CMCI   0x2F0
#define APIC_ICR    0x300
#define APIC_ICR2   0x310
#define APIC_LVTT   0x320
#define APIC_LVTTHM 0x330
#define APIC_LVTPC  0x340
#define APIC_LVT0   0x350
#define APIC_LVT1   0x360
#define APIC_LVTERR 0x370
#define APIC_TMICT  0x380
#define APIC_TMCCT  0x390
#define APIC_TDCR   0x3E0

#define LVT_MASKED  (1u << 16)
#define SVR_ENABLE  (1u << 8)

static uint32_t reg(struct kvm_vcpu *v, uint32_t off)
{
    uint32_t x;
    memcpy(&x, v->apic + off, 4);
    return x;
}

static void set_reg(struct kvm_vcpu *v, uint32_t off, uint32_t x)
{
    memcpy(v->apic + off, &x, 4);
}

static int bit_test(struct kvm_vcpu *v, uint32_t base, int vec)
{
    return (reg(v, base + 0x10 * (uint32_t)(vec / 32)) >> (vec % 32)) & 1;
}

static void bit_set(struct kvm_vcpu *v, uint32_t base, int vec, int on)
{
    uint32_t off = base + 0x10 * (uint32_t)(vec / 32), x = reg(v, off);
    x = on ? x | (1u << (vec % 32)) : x & ~(1u << (vec % 32));
    set_reg(v, off, x);
}

/* the highest vector set in the 256 bits at base, or -1 */
static int highest(struct kvm_vcpu *v, uint32_t base)
{
    for (int i = 7; i >= 0; i--) {
        uint32_t x = reg(v, base + 0x10 * (uint32_t)i);
        if (x)
            return i * 32 + 31 - __builtin_clz(x);
    }
    return -1;
}

static int sw_enabled(struct kvm_vcpu *v)
{
    return (v->apic_base & (1ull << 11)) && (reg(v, APIC_SVR) & SVR_ENABLE);
}

static void update_ppr(struct kvm_vcpu *v)
{
    uint32_t tpr = reg(v, APIC_TPR) & 0xFF;
    int isr = highest(v, APIC_ISR);
    uint32_t isrv = isr < 0 ? 0 : (uint32_t)isr;
    set_reg(v, APIC_PPR, (tpr & 0xF0) >= (isrv & 0xF0) ? tpr : (isrv & 0xF0));
}

void lapic_reset(struct kvm_vcpu *v)
{
    memset(v->apic, 0, sizeof v->apic);
    set_reg(v, APIC_ID, (uint32_t)v->id << 24);
    set_reg(v, APIC_VER, 0x14 | (5u << 16));    /* (an integrated APIC, LVTs 0..5; as KVM's) */
    set_reg(v, APIC_DFR, 0xFFFFFFFFu);
    set_reg(v, APIC_SVR, 0xFF);
    for (uint32_t o = APIC_LVTT; o <= APIC_LVTERR; o += 0x10)
        set_reg(v, o, LVT_MASKED);
    set_reg(v, APIC_CMCI, LVT_MASKED);
    v->timer_due = v->timer_period = 0;
}

/* ---- delivery ---- */

/* an interrupt into v's IRR (level: TMR set, for the EOI's exit); v to look */
static void accept(struct kvm_vcpu *v, int vec, int level)
{
    if (vec < 16) {                     /* (vectors 0-15 are illegal: an error, not delivered) */
        set_reg(v, APIC_ESR, reg(v, APIC_ESR) | (1u << 6));
        return;
    }
    bit_set(v, APIC_IRR, vec, 1);
    bit_set(v, APIC_TMR, vec, level);
    if (v->mp_state == 3)
        v->mp_state = 0;                /* (out of HLT: it looks at the flags itself) */
    kvm_kick(v);
}

static int ldr_match(struct kvm_vcpu *v, uint32_t dest)
{
    uint32_t ldr = reg(v, APIC_LDR) >> 24, model = reg(v, APIC_DFR) >> 28;
    if (model == 0xF)                   /* flat */
        return (ldr & dest) != 0;
    return (ldr >> 4) == (dest >> 4) && (ldr & dest & 0xF) != 0;      /* cluster */
}

/* delivery mode: 0 fixed, 1 lowest priority (to the first that matches), 4 NMI, 5 INIT, 6 SIPI;
   shorthand: 0 none, 1 self, 2 all, 3 all but self. The count of vCPUs it reached. */
static int deliver(struct kvm_vm *vm, struct kvm_vcpu *src, int shorthand, int logical, uint32_t dest, int mode,
                   int vec, int level, int trig)
{
    int n = 0;
    for (int i = 0; i < vm->nvcpu; i++) {
        struct kvm_vcpu *v = vm->vcpu[i];
        if (!v)
            continue;
        int hit;
        if (shorthand == 1)
            hit = v == src;
        else if (shorthand == 2)
            hit = 1;
        else if (shorthand == 3)
            hit = v != src;
        else if (!logical)
            hit = dest == 0xFF || (reg(v, APIC_ID) >> 24) == dest;
        else
            hit = dest == 0xFF || ldr_match(v, dest);
        if (!hit || !(v->apic_base & (1ull << 11)))
            continue;
        switch (mode) {
        case 0:
        case 1:
            if (!sw_enabled(v))
                continue;
            accept(v, vec, trig);
            break;
        case 4:
            v->nmi_pending = 1;
            if (v->mp_state == 3)
                v->mp_state = 0;
            kvm_kick(v);
            break;
        case 5:
            if (level || trig == 0) {   /* (INIT de-assert, level 0 with level trigger: nothing) */
                if (v->id != 0 || v != src) {
                    v->mp_state = 2;    /* INIT_RECEIVED: waits for a SIPI */
                    v->sipi_pending = 0;
                    kvm_kick(v);
                }
            }
            break;
        case 6:
            if (v->mp_state == 2) {
                v->sipi_pending = 1;
                v->sipi_vector = vec;
                kvm_kick(v);
            }
            break;
        default:
            continue;                   /* (SMI, ExtINT by IPI: not here) */
        }
        n++;
        if (mode == 1)
            break;
    }
    return n;
}

long lapic_msi(struct kvm_vm *vm, uint32_t addr_lo, uint32_t data)
{
    if ((addr_lo & 0xFFF00000u) != 0xFEE00000u)
        return 0;
    uint32_t dest = (addr_lo >> 12) & 0xFF;
    int logical = (addr_lo >> 2) & 1;
    int mode = (int)((data >> 8) & 7), vec = (int)(data & 0xFF), trig = (int)((data >> 15) & 1);
    return deliver(vm, 0, 0, logical, dest, mode, vec, 1, trig);
}

int lapic_pending(struct kvm_vcpu *v)
{
    if (!sw_enabled(v))
        return -1;
    int vec = highest(v, APIC_IRR);
    if (vec < 0)
        return -1;
    update_ppr(v);
    if ((uint32_t)(vec & 0xF0) <= (reg(v, APIC_PPR) & 0xF0))
        return -1;
    return vec;
}

void lapic_ack(struct kvm_vcpu *v, int vec)
{
    bit_set(v, APIC_IRR, vec, 0);
    bit_set(v, APIC_ISR, vec, 1);
    update_ppr(v);
}

int lapic_accepts_extint(struct kvm_vcpu *v)
{
    if (!(v->apic_base & (1ull << 11)) || !(reg(v, APIC_SVR) & SVR_ENABLE))
        return 1;                       /* (an APIC off passes the PIC's through) */
    uint32_t l = reg(v, APIC_LVT0);
    return !(l & LVT_MASKED) && ((l >> 8) & 7) == 7;
}

void lapic_set_tpr(struct kvm_vcpu *v, uint64_t cr8)
{
    set_reg(v, APIC_TPR, (uint32_t)(cr8 & 15) << 4);
    update_ppr(v);
}

uint64_t lapic_get_tpr(struct kvm_vcpu *v)
{
    return (reg(v, APIC_TPR) >> 4) & 15;
}

/* ---- the timer ---- */

static uint64_t divide(struct kvm_vcpu *v)
{
    uint32_t d = reg(v, APIC_TDCR);
    uint32_t k = ((d & 3) | ((d >> 1) & 4));
    return k == 7 ? 1 : 2ull << k;
}

static void timer_start(struct kvm_vcpu *v)
{
    uint32_t count = reg(v, APIC_TMICT), lvt = reg(v, APIC_LVTT);
    v->timer_due = v->timer_period = 0;
    if (!count || ((lvt >> 17) & 3) == 2)       /* (stopped; TSC-deadline mode: not offered) */
        return;
    uint64_t ns = (uint64_t)count * divide(v);  /* (a 1 GHz bus) */
    v->timer_start = clock_ns();
    v->timer_due = v->timer_start + ns;
    if (((lvt >> 17) & 3) == 1)
        v->timer_period = ns < 10000 ? 10000 : ns;      /* (periodic; not faster than 100 kHz: a guest cannot flood the host) */
}

void lapic_timer_check(struct kvm_vcpu *v, uint64_t now)
{
    if (!v->timer_due || now < v->timer_due)
        return;
    uint32_t lvt = reg(v, APIC_LVTT);
    if (!(lvt & LVT_MASKED) && sw_enabled(v))
        accept(v, (int)(lvt & 0xFF), 0);
    if (v->timer_period) {
        v->timer_start = v->timer_due;
        v->timer_due += v->timer_period;
        if (v->timer_due <= now)        /* (behind: from now, not a burst) */
            v->timer_due = now + v->timer_period;
    } else {
        v->timer_due = 0;
    }
}

static uint32_t current_count(struct kvm_vcpu *v)
{
    if (!v->timer_due)
        return 0;
    uint64_t now = clock_ns();
    if (now >= v->timer_due)
        return 0;
    return (uint32_t)((v->timer_due - now) / divide(v));
}

/* ---- the registers ---- */

int lapic_read(struct kvm_vcpu *v, uint32_t off, uint32_t *val)
{
    off &= 0xFF0;
    if (off >= 0x400) {
        *val = 0;
        return 0;
    }
    if (off == APIC_TMCCT)
        *val = current_count(v);
    else if (off == APIC_PPR) {
        update_ppr(v);
        *val = reg(v, off);
    } else if (off == APIC_EOI || off == APIC_ICR2 + 0x10)
        *val = 0;
    else
        *val = reg(v, off);
    return 0;
}

int lapic_write(struct kvm_vcpu *v, uint32_t off, uint32_t x)
{
    off &= 0xFF0;
    switch (off) {
    case APIC_ID:
        set_reg(v, off, x & 0xFF000000u);
        break;
    case APIC_TPR:
        set_reg(v, off, x & 0xFF);
        update_ppr(v);
        break;
    case APIC_EOI: {
        int vec = highest(v, APIC_ISR);
        if (vec < 0)
            break;
        bit_set(v, APIC_ISR, vec, 0);
        update_ppr(v);
        if (bit_test(v, APIC_TMR, vec))
            return vec + 1;             /* (level: the VMM's IOAPIC to know) */
        break;
    }
    case APIC_LDR:
        set_reg(v, off, x & 0xFF000000u);
        break;
    case APIC_DFR:
        set_reg(v, off, x | 0x0FFFFFFFu);
        break;
    case APIC_SVR:
        set_reg(v, off, x & 0x13FF);
        if (!(x & SVR_ENABLE))          /* (software-disabled: every LVT masked) */
            for (uint32_t o = APIC_LVTT; o <= APIC_LVTERR; o += 0x10)
                set_reg(v, o, reg(v, o) | LVT_MASKED);
        break;
    case APIC_ESR:
        set_reg(v, off, 0);
        break;
    case APIC_ICR: {
        set_reg(v, off, x & ~(1u << 12));       /* (delivered at once: never pending) */
        uint32_t hi = reg(v, APIC_ICR2);
        deliver(v->vm, v, (int)((x >> 18) & 3), (int)((x >> 11) & 1), hi >> 24, (int)((x >> 8) & 7),
                (int)(x & 0xFF), (int)((x >> 14) & 1), (int)((x >> 15) & 1));
        break;
    }
    case APIC_ICR2:
        set_reg(v, off, x & 0xFF000000u);
        break;
    case APIC_LVTT: {
        uint32_t old = reg(v, off);
        set_reg(v, off, (sw_enabled(v) ? x : x | LVT_MASKED) & 0x700FF);
        if ((x ^ old) & 0x60000)        /* (another mode: the count starts again, as KVM's) */
            timer_start(v);
        break;
    }
    case APIC_LVTTHM: case APIC_LVTPC: case APIC_LVT0: case APIC_LVT1: case APIC_LVTERR: case APIC_CMCI:
        set_reg(v, off, (sw_enabled(v) ? x : x | LVT_MASKED) & 0x1F7FF);
        break;
    case APIC_TMICT:
        set_reg(v, off, x);
        timer_start(v);
        break;
    case APIC_TDCR:
        set_reg(v, off, x & 0xB);
        break;
    default:
        break;                          /* (read-only ones, reserved: ignored) */
    }
    return 0;
}

/* ---- GSI routing and irqfds ---- */

struct kvm_irq_routing_entry {
    uint32_t gsi, type, flags, pad;
    union {
        struct { uint32_t address_lo, address_hi, data, devid; } msi;
        uint32_t pad8[8];
    } u;
};

long kvm_set_gsi_routing(struct kvm_vm *vm, uint64_t arg)
{
    uint32_t h[2];
    if (copy_from_user(h, arg, 8))
        return -EFAULT;
    if (h[0] > KVM_GSIS || h[1])
        return -EINVAL;
    if (!vm->split)
        return h[0] ? -ENXIO : 0;
    static struct kvm_route nr[KVM_GSIS];
    memset(nr, 0, sizeof nr);
    for (uint32_t i = 0; i < h[0]; i++) {
        struct kvm_irq_routing_entry e;
        if (copy_from_user(&e, arg + 8 + (uint64_t)i * sizeof e, sizeof e))
            return -EFAULT;
        if (e.type != 2 || e.gsi >= KVM_GSIS || e.flags)
            return -EINVAL;             /* (MSI routes only: no in-kernel IOAPIC or PIC to route to) */
        nr[e.gsi].used = 1;
        nr[e.gsi].addr_lo = e.u.msi.address_lo;
        nr[e.gsi].addr_hi = e.u.msi.address_hi;
        nr[e.gsi].data = e.u.msi.data;
    }
    memcpy(vm->route, nr, sizeof nr);
    return 0;
}

static void irqfd_deliver(struct kvm_irqfd_ent *q)
{
    struct kvm_vm *vm = q->vm;
    q->fired = 0;
    eventfd_take(q->ev);                /* (its count the kernel's, as Linux's irqfd) */
    if (q->gsi < KVM_GSIS && vm->route[q->gsi].used)
        lapic_msi(vm, vm->route[q->gsi].addr_lo, vm->route[q->gsi].data);
}

static int irqfd_bit = -1;
static struct kvm_vm *irqfd_vms[16];

static void irqfd_deferred(void)
{
    for (int k = 0; k < 16; k++) {
        struct kvm_vm *vm = irqfd_vms[k];
        if (!vm)
            continue;
        for (int i = 0; i < KVM_IRQFDS; i++)
            if (vm->irqfd[i].used && vm->irqfd[i].fired)
                irqfd_deliver(&vm->irqfd[i]);
    }
}

/* the eventfd's hook: under the lock (a write(2)) delivered now, else (an interrupt handler) soon */
static void irqfd_hook(void *arg)
{
    struct kvm_irqfd_ent *q = arg;
    if (bkl_mine()) {
        irqfd_deliver(q);
        return;
    }
    q->fired = 1;
    if (irqfd_bit >= 0)
        defer_raise(irqfd_bit);
}

long kvm_irqfd(struct kvm_vm *vm, uint64_t arg)
{
    struct { uint32_t fd, gsi, flags, resamplefd; uint8_t pad[16]; } a;
    if (copy_from_user(&a, arg, sizeof a))
        return -EFAULT;
    if (!vm->split)
        return -ENXIO;
    if (a.flags & ~1u)
        return -EINVAL;                 /* (KVM_IRQFD_FLAG_RESAMPLE: not offered) */
    struct file *ev = fd_get((long)(int32_t)a.fd);
    if (!ev || ev->kind != FILE_EVENTFD)
        return -EINVAL;
    if (a.flags & 1) {                  /* deassign */
        for (int i = 0; i < KVM_IRQFDS; i++) {
            struct kvm_irqfd_ent *q = &vm->irqfd[i];
            if (q->used && q->ev == ev && q->gsi == a.gsi) {
                eventfd_hook(q->ev, 0, 0);
                file_close(q->ev);
                memset(q, 0, sizeof *q);
                return 0;
            }
        }
        return -ENOENT;
    }
    if (a.gsi >= KVM_GSIS)
        return -EINVAL;
    struct kvm_irqfd_ent *slot = 0;
    for (int i = 0; i < KVM_IRQFDS; i++) {
        if (vm->irqfd[i].used && vm->irqfd[i].ev == ev)
            return -EBUSY;
        if (!vm->irqfd[i].used && !slot)
            slot = &vm->irqfd[i];
    }
    if (!slot)
        return -ENOSPC;
    if (irqfd_bit < 0)
        irqfd_bit = defer_register(irqfd_deferred);
    int k;
    for (k = 0; k < 16 && irqfd_vms[k] != vm; k++)
        ;
    if (k == 16) {
        for (k = 0; k < 16 && irqfd_vms[k]; k++)
            ;
        if (k == 16)
            return -ENOSPC;
        irqfd_vms[k] = vm;
    }
    if (eventfd_hook(ev, irqfd_hook, slot) < 0)
        return -EBUSY;                  /* (another irqfd's already) */
    slot->used = 1;
    slot->gsi = a.gsi;
    slot->vm = vm;
    slot->ev = file_dup(ev);
    if (eventfd_take(ev))               /* (signalled before: delivered now) */
        irqfd_deliver(slot);
    return 0;
}

void kvm_irqfd_release(struct kvm_vm *vm)
{
    for (int i = 0; i < KVM_IRQFDS; i++) {
        struct kvm_irqfd_ent *q = &vm->irqfd[i];
        if (q->used) {
            eventfd_hook(q->ev, 0, 0);
            file_close(q->ev);
        }
        memset(q, 0, sizeof *q);
    }
    for (int k = 0; k < 16; k++)
        if (irqfd_vms[k] == vm)
            irqfd_vms[k] = 0;
}

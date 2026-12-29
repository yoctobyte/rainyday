/* Rainyday aarch64: a guest's interrupt controller (kvm.c): a GICv3 as Linux's
   KVM shows one (ARM IHI 0069). Its distributor and redistributors are
   memory the guest traps on: emulated here. Its CPU interface is the
   hardware's, fed by list registers: each entry puts the interrupts due
   there, each exit takes back what became of them. Message interrupts
   come by the ITS (vits.c); one security state, one group. Under the big lock. */
#include <stdint.h>
#include "../../kvm.h"
#include "../../errno.h"
#include "../../kmalloc.h"
#include "../../mm.h"
#include "../../uaccess.h"
#include "../../lib/string.h"
#include "asm/smp.h"
#include "arm64.h"
#include "kvm_arm.h"

#define DIST_SIZE   0x10000
#define REDIST_SIZE 0x20000             /* each vCPU's: a frame for itself, one for its own interrupts */
#define VTIMER 27
#define PTIMER 30

#define LR_PENDING (1UL << 62)
#define LR_ACTIVE  (1UL << 63)
#define LR_HW      (1UL << 61)
#define LR_GROUP1  (1UL << 60)
#define LR_EOI     (1UL << 41)          /* (not HW) tell when it is done */

int vgic_create(struct kvm_vm *vm)
{
    if (vm->vgic)
        return -EEXIST;
    if (!(vm->spi = kzalloc((VIRQS + NVLPI) * sizeof *vm->spi)))
        return -ENOMEM;
    for (int i = 0; i < VIRQS + NVLPI; i++)
        vm->spi[i].on = -1;
    vm->vgic = 1;
    vm->nirqs = 256;
    vm->dist_gpa = vm->redist_gpa = ~0ULL;
    return 0;
}

void vgic_free(struct kvm_vm *vm)
{
    if (vm->spi)
        kfree(vm->spi);
}

void vgic_vcpu_reset(struct kvm_vcpu *v)
{
    memset(v->priv, 0, sizeof v->priv);
    for (int i = 0; i < 32; i++) {
        v->priv[i].on = -1;
        v->priv[i].edge = i < 16;
        v->priv[i].enabled = i < 16;
    }
    v->nlr_used = 0;
    v->lpis_on = 0;
    v->propbaser = v->pendbaser = 0;
    v->c->ich_vmcr = 0;
    memset(v->c->ap1r, 0, sizeof v->c->ap1r);
}

static struct virq *virq(struct kvm_vcpu *v, int irq)
{
    return irq < 32 ? &v->priv[irq] : &v->vm->spi[irq];
}

static int pending(const struct virq *q) { return q->latch || (!q->edge && q->line); }

/* ---- the VMM's settings ---- */

static int overlap(uint64_t a, uint64_t n, uint64_t b, uint64_t m) { return b != ~0ULL && a < b + m && b < a + n; }

long vgic_attr(struct kvm_vm *vm, int what, uint32_t group, uint64_t attr, uint64_t arg)
{
    if (group == 0 && (attr == 2 || attr == 3)) {       /* where they lie: the distributor, the redistributors */
        uint64_t a, *p = attr == 2 ? &vm->dist_gpa : &vm->redist_gpa;
        if (what == 2)
            return 0;
        if (what == 1)
            return copy_to_user(arg, p, 8) ? -EFAULT : 0;
        if (copy_from_user(&a, arg, 8))
            return -EFAULT;
        if (*p != ~0ULL)
            return -EEXIST;
        if ((a & 0xFFFF) || a >> 40)
            return a & 0xFFFF ? -EINVAL : -E2BIG;
        if (attr == 2 ? overlap(a, DIST_SIZE, vm->redist_gpa, REDIST_SIZE) : overlap(a, REDIST_SIZE, vm->dist_gpa, DIST_SIZE))
            return -EINVAL;
        *p = a;
        return 0;
    }
    if (group == 3 && attr == 0) {      /* how many interrupts */
        uint32_t n = (uint32_t)vm->nirqs;
        if (what == 2)
            return 0;
        if (what == 1)
            return copy_to_user(arg, &n, 4) ? -EFAULT : 0;
        if (copy_from_user(&n, arg, 4))
            return -EFAULT;
        if (n < 64 || n > VIRQS || (n & 31))
            return -EINVAL;
        if (vm->vgic_ready)
            return -EBUSY;
        vm->nirqs = (int)n;
        return 0;
    }
    if (group == 4 && attr == 0) {      /* start */
        if (what == 1)
            return -ENXIO;
        if (what == 0)                  /* (where it lies may be said later: before the first KVM_RUN) */
            vm->vgic_ready = 1;
        return 0;
    }
    return -ENXIO;
}

/* ---- lines ---- */

/* irq's state changed: whom it may concern, told */
static void told(struct kvm_vm *vm, struct kvm_vcpu *own, int irq)
{
    if (irq >= 32) {
        vm->hot[irq / 64] |= 1UL << irq % 64;
        own = vm->spi[irq].target < KVM_VCPUS ? vm->vcpu[vm->spi[irq].target] : 0;
    }
    struct kvm_vcpu *v = own;
    if (v && pending(virq(v, irq)) && virq(v, irq)->enabled)
        kvm_kick(v);
}

void vgic_told(struct kvm_vm *vm, int i) { told(vm, 0, i); }

void vgic_line(struct kvm_vm *vm, int vcpu, int irq, int up)
{
    if (!vm->vgic_ready || irq < 16 || irq >= vm->nirqs || irq >= 1020 || (irq < 32 && !vm->vcpu[vcpu]))
        return;
    struct virq *q = irq < 32 ? &vm->vcpu[vcpu]->priv[irq] : &vm->spi[irq];
    if (q->edge && up && !q->line)
        q->latch = 1;
    q->line = (uint8_t)(up != 0);
    told(vm, irq < 32 ? vm->vcpu[vcpu] : 0, irq);
}

void vgic_pulse(struct kvm_vm *vm, int irq)
{
    vgic_line(vm, 0, irq, 1);
    vgic_line(vm, 0, irq, 0);
}

/* ICC_SGI1R_EL1 written: a message to other vCPUs */
void vgic_sgi(struct kvm_vcpu *v, uint64_t r)
{
    int irq = (int)(r >> 24 & 15);
    uint64_t aff = (r >> 48 & 0xFF) << 32 | (r >> 32 & 0xFF) << 16 | (r >> 16 & 0xFF) << 8;
    for (int i = 0; i < KVM_VCPUS; i++) {
        struct kvm_vcpu *o = v->vm->vcpu[i];
        if (!o)
            continue;
        uint64_t m = kvm_mpidr(i) & 0xFF00FFFFFFULL;
        int to = r >> 40 & 1 ? o != v
                             : (m & ~0xFFULL) == aff && (m & 0xF0) >> 4 == (r >> 44 & 15) && (r >> (m & 15) & 1);
        if (!to)
            continue;
        o->priv[irq].latch = 1;
        told(v->vm, o, irq);
    }
}

/* ---- the registers ---- */

enum { B_ENABLED, B_PENDING, B_ACTIVE };

static uint32_t bits_get(struct kvm_vcpu *v, int first, int which)
{
    uint32_t r = 0;
    for (int i = 0; i < 32 && first + i < v->vm->nirqs; i++) {
        struct virq *q = virq(v, first + i);
        r |= (uint32_t)(which == B_ENABLED ? q->enabled : which == B_PENDING ? pending(q) : q->active) << i;
    }
    return r;
}

static void bits_put(struct kvm_vcpu *v, int first, int which, uint32_t val, int set)
{
    for (int i = 0; i < 32; i++) {
        int irq = first + i;
        if (!(val >> i & 1) || irq >= v->vm->nirqs || irq >= 1020)
            continue;
        struct virq *q = virq(v, irq);
        if (which == B_ENABLED) {
            q->enabled = (uint8_t)(irq < 16 || set);
        } else if (which == B_PENDING) {
            q->latch = (uint8_t)set;
        } else {
            q->active = (uint8_t)set;
            q->on = set ? (int8_t)(irq < 32 ? v->id : v->vm->spi[irq].target) : -1;
        }
        told(v->vm, v, irq);
    }
}

/* the registers both frames have, for interrupts from base on (their number
   by the offset); v: whose private ones */
static uint32_t common_read(struct kvm_vcpu *v, uint32_t off)
{
    int w = (int)(off & 0x7F) * 8;
    switch (off & ~0x7Fu) {
    case 0x080: return 0xFFFFFFFF;      /* IGROUPR: group 1 */
    case 0x100: case 0x180: return bits_get(v, w, B_ENABLED);
    case 0x200: case 0x280: return bits_get(v, w, B_PENDING);
    case 0x300: case 0x380: return bits_get(v, w, B_ACTIVE);
    }
    uint32_t r = 0;
    if (off >= 0x400 && off < 0x800) {
        for (int i = 0; i < 4 && (int)off - 0x400 + i < v->vm->nirqs; i++)
            r |= (uint32_t)virq(v, (int)off - 0x400 + i)->prio << (8 * i);
    } else if (off >= 0xC00 && off < 0xD00) {
        for (int i = 0, irq = (int)(off - 0xC00) * 4; i < 16 && irq + i < v->vm->nirqs; i++)
            r |= (uint32_t)virq(v, irq + i)->edge << (2 * i + 1);
    }
    return r;
}

static void common_write(struct kvm_vcpu *v, uint32_t off, uint32_t val, uint32_t mask)
{
    int w = (int)(off & 0x7F) * 8;
    val &= mask;
    switch (off & ~0x7Fu) {
    case 0x100: case 0x180: bits_put(v, w, B_ENABLED, val, !(off & 0x80)); return;
    case 0x200: case 0x280: bits_put(v, w, B_PENDING, val, !(off & 0x80)); return;
    case 0x300: case 0x380: bits_put(v, w, B_ACTIVE, val, !(off & 0x80)); return;
    }
    if (off >= 0x400 && off < 0x800) {
        for (int i = 0; i < 4 && (int)off - 0x400 + i < v->vm->nirqs; i++)
            if (mask >> (8 * i) & 0xFF)
                virq(v, (int)off - 0x400 + i)->prio = (uint8_t)(val >> (8 * i) & 0xF8);        /* (32 priorities) */
    } else if (off >= 0xC04 && off < 0xD00) {
        for (int i = 0, irq = (int)(off - 0xC00) * 4; i < 16 && irq + i < v->vm->nirqs; i++)
            if (mask >> (2 * i + 1) & 1) {
                virq(v, irq + i)->edge = (uint8_t)(val >> (2 * i + 1) & 1);
                told(v->vm, v, irq + i);
            }
    }
}

static uint32_t id_reg(uint32_t off) { return off == 0xFFE8 ? 0x3B : 0; }       /* PIDR2: architecture 3 */

static uint32_t dist_read(struct kvm_vcpu *v, uint32_t off)
{
    struct kvm_vm *vm = v->vm;
    if (off == 0x0000)                  /* CTLR: group 1 on; affinity routing, one security state: always */
        return (vm->dist_on ? 2u : 0) | 1u << 4 | 1u << 6;
    if (off == 0x0004)                  /* TYPER: how many, 10 bits of number, one CPU per affinity */
        return (uint32_t)(vm->nirqs / 32 - 1) | (vm->its ? 1u << 17 | 15u << 19 : 9u << 19);     /* (LPIs: 16 bits) */
    if (off == 0x0008)
        return 0x4B00043B;              /* IIDR: KVM's */
    if (off >= 0x6000 && off < 0x8000) {
        int irq = (int)(off - 0x6000) / 8;
        return irq < 32 || irq >= vm->nirqs || (off & 4) ? 0 : (uint32_t)(kvm_mpidr(vm->spi[irq].target) & 0xFFFFFF);
    }
    if (off >= 0xFFD0)
        return id_reg(off);
    /* (the CPU's own are the redistributor's) */
    uint32_t r = off & 0x7F;
    if ((off >= 0x80 && off < 0x400 && r < 4) || (off >= 0x400 && off < 0x420) || (off >= 0xC00 && off < 0xC08))
        return 0;
    return off < 0xD00 ? common_read(v, off) : 0;
}

static void dist_write(struct kvm_vcpu *v, uint32_t off, uint32_t val, uint32_t mask)
{
    struct kvm_vm *vm = v->vm;
    if (off == 0) {
        vm->dist_on = val >> 1 & 1;
        for (int i = 0; vm->dist_on && i < vm->nvcpu; i++)
            if (vm->vcpu[i])
                kvm_kick(vm->vcpu[i]);
        return;
    }
    if (off >= 0x6000 && off < 0x8000) {
        int irq = (int)(off - 0x6000) / 8;
        if (irq < 32 || irq >= vm->nirqs || (off & 4))
            return;
        for (int i = 0; i < vm->nvcpu; i++)
            if (vm->vcpu[i] && (kvm_mpidr(i) & 0xFFFFFF) == (val & 0xFFFFFF))
                vm->spi[irq].target = (uint8_t)i;
        told(vm, 0, irq);
        return;
    }
    if ((off >= 0x80 && off < 0x400 && (off & 0x7F) < 4) || (off >= 0x400 && off < 0x420) || (off >= 0xC00 && off < 0xC08))
        return;
    if (off < 0xD00)
        common_write(v, off, val, mask);
}

static uint32_t redist_read(struct kvm_vcpu *v, uint32_t off)
{
    if (off >= 0x10000) {
        off -= 0x10000;
        uint32_t r = off & 0x7F;
        return (off >= 0x80 && off < 0x400 && r < 4) || (off >= 0x400 && off < 0x420) || (off >= 0xC00 && off < 0xC08)
                   ? common_read(v, off) : 0;
    }
    uint64_t m = kvm_mpidr(v->id);
    int last = 1;
    for (int i = v->id + 1; i < KVM_VCPUS; i++)
        last &= !v->vm->vcpu[i];
    switch (off) {
    case 0x0000: return (uint32_t)v->lpis_on;
    case 0x0004: return 0x4B00043B;
    case 0x0008: return (uint32_t)v->id << 8 | (uint32_t)last << 4 | (v->vm->its ? 1 : 0);      /* TYPER; LPIs */
    case 0x0070: return (uint32_t)v->propbaser;
    case 0x0074: return (uint32_t)(v->propbaser >> 32);
    case 0x0078: return (uint32_t)v->pendbaser;
    case 0x007C: return (uint32_t)(v->pendbaser >> 32) & ~(1u << 30);
    case 0x000C: return (uint32_t)(m & 0xFFFFFF);
    }
    return off >= 0xFFD0 ? id_reg(off) : 0;     /* (WAKER: awake) */
}

static void redist_write(struct kvm_vcpu *v, uint32_t off, uint32_t val, uint32_t mask)
{
    if (off < 0x10000) {
        uint64_t *r = off < 0x78 ? &v->propbaser : &v->pendbaser;
        int sh = off & 4 ? 32 : 0;
        if (off == 0 && v->vm->its && (val & 1))
            v->lpis_on = 1;             /* (once on they stay so) */
        else if (off >= 0x70 && off < 0x80 && !v->lpis_on)
            *r = (*r & ~(0xFFFFFFFFUL << sh)) | (uint64_t)val << sh;
        return;
    }
    off -= 0x10000;
    if ((off >= 0x80 && off < 0x400 && (off & 0x7F) < 4) || (off >= 0x400 && off < 0x420) || off == 0xC04)
        common_write(v, off, val, mask);
}

int vgic_mmio(struct kvm_vcpu *v, uint64_t gpa, int len, int write, uint64_t *val)
{
    struct kvm_vm *vm = v->vm;
    if (!vm->vgic_ready)
        return 0;
    uint64_t off = gpa - vm->dist_gpa;
    if (vm->its && len >= 4 && !(gpa & (uint64_t)(len - 1))) {
        uint32_t w = (uint32_t)*val, w2 = (uint32_t)(*val >> 32);
        if (vits_mmio(v, gpa, write, &w)) {
            if (len == 8)
                vits_mmio(v, gpa + 4, write, &w2);
            if (!write)
                *val = w | (len == 8 ? (uint64_t)w2 << 32 : 0);
            return 1;
        }
    }
    struct kvm_vcpu *who = v;
    int dist = gpa >= vm->dist_gpa && off < DIST_SIZE;
    if (!dist) {
        off = gpa - vm->redist_gpa;
        if (gpa < vm->redist_gpa || off >= (uint64_t)vm->nvcpu * REDIST_SIZE)
            return 0;
        who = vm->vcpu[off / REDIST_SIZE];
        off %= REDIST_SIZE;
    }
    if (!write)
        *val = 0;
    if (!who || (off & (uint64_t)(len - 1)))
        return 1;                       /* (nobody there, or crooked: reads as 0) */
    for (int at = 0; at < len; at += 4) {       /* by words; a byte within its own */
        uint32_t o = (uint32_t)(off + (uint64_t)at), sh = len < 4 ? (o & 3) * 8 : 0;
        uint32_t mask = len < 4 ? ((1u << (8 * len)) - 1) << sh : 0xFFFFFFFF;
        o &= ~3u;
        if (write) {
            uint32_t x = (uint32_t)(*val >> (8 * at)) << sh;
            if (dist)
                dist_write(who, o, x, mask);
            else
                redist_write(who, o, x, mask);
        } else {
            uint32_t x = dist ? dist_read(who, o) : redist_read(who, o);
            *val |= (uint64_t)((x & mask) >> sh) << (8 * at);
        }
    }
    return 1;
}

/* ---- the list registers ---- */

/* is irq for v now: active there, or pending, on and v's to take */
static int due(struct kvm_vcpu *v, struct virq *q, int irq)
{
    if (q->active)
        return q->on == v->id;
    return v->vm->dist_on && pending(q) && q->enabled && (irq < 32 || (q->target == v->id && (irq < VIRQS || v->lpis_on)));
}

/* the next after i that may be due: the CPU's own, then those marked; -1: no more */
static int next(struct kvm_vcpu *v, int i)
{
    if (++i < 32)
        return i;
    for (int w = i / 64; w < (VIRQS + NVLPI) / 64; w++, i = w * 64) {
        uint64_t m = v->vm->hot[w] & (~0UL << i % 64);
        for (; m; m &= m - 1) {
            int k = w * 64 + __builtin_ctzl(m);
            struct virq *q = &v->vm->spi[k];
            if (q->active || pending(q))
                return k;
            v->vm->hot[w] &= ~(1UL << k % 64);
        }
    }
    return -1;
}

static void timers(struct kvm_vcpu *v)
{
    v->priv[VTIMER].line = (uint8_t)kvm_timer_line(v, 0);
    v->priv[PTIMER].line = (uint8_t)kvm_timer_line(v, 1);
}

int vgic_any(struct kvm_vcpu *v)
{
    if (!v->vm->vgic_ready)
        return 0;
    timers(v);
    for (int i = next(v, -1); i >= 0; i = next(v, i)) {
        struct virq *q = virq(v, i);
        if (!q->active && due(v, q, i))
            return 1;
    }
    return 0;
}

/* The timer's own interrupt: the guest's runs on the real virtual timer,
   whose line comes to the kernel first (kvm.c, an exit). While the guest
   has it to deal with it is active in the real GIC, so that it does not
   come again; the guest's end of interrupt ends the real one too (LR_HW). */
void vgic_load(struct kvm_vcpu *v)
{
    struct hyp_ctx *c = v->c;
    v->nlr_used = 0;
    c->ich_hcr = 0;
    memset(c->lr, 0, sizeof c->lr);
    if (!v->vm->vgic_ready) {
        v->vt_hw = 0;
        return;
    }
    timers(v);
    int best[16], n = 0, more = 0;
    for (int i = next(v, -1); i >= 0; i = next(v, i)) {
        struct virq *q = virq(v, i);
        if (!due(v, q, i))
            continue;
        int at = n;                     /* (by priority, the lowest number first among equals; active ones before all) */
        while (at > 0) {
            struct virq *p = virq(v, best[at - 1]);
            if (p->active > q->active || (p->active == q->active && p->prio <= q->prio))
                break;
            at--;
        }
        if (at >= kvm_nlr) {
            more = 1;
            continue;
        }
        if (n == kvm_nlr) {
            more = 1;
            n--;
        }
        for (int k = n; k > at; k--)
            best[k] = best[k - 1];
        best[at] = i;
        n++;
    }
    v->vt_hw = 0;
    for (int k = 0; k < n; k++) {
        struct virq *q = virq(v, best[k]);
        v->lr_latch[k] = 0;
        uint64_t lr = (uint64_t)(best[k] < VIRQS ? best[k] : vits_intid(v->vm, best[k] - VIRQS)) | (uint64_t)q->prio << 48 | LR_GROUP1;
        if (q->active)
            lr |= LR_ACTIVE;
        if (pending(q) && q->enabled && !(q->active && best[k] == VTIMER)) {
            lr |= LR_PENDING;
            v->lr_latch[k] = q->latch;
            q->latch = 0;
        }
        if (best[k] == VTIMER) {
            lr |= LR_HW | (uint64_t)VTIMER << 32;       /* (never active and pending both: HW's rule) */
            v->vt_hw = 1;
        } else if (!q->edge) {
            lr |= LR_EOI;               /* (its line may still be up then: looked at again) */
        }
        c->lr[k] = lr;
        v->lr_irq[k] = best[k];
    }
    v->nlr_used = n;
    c->ich_hcr = 1 | (more ? 1 << 1 : 0);       /* on; and told when the registers run empty */
}

void vgic_store(struct kvm_vcpu *v)
{
    for (int k = 0; k < v->nlr_used; k++) {
        struct virq *q = virq(v, v->lr_irq[k]);
        uint64_t lr = v->c->lr[k];
        q->active = (lr & LR_ACTIVE) && v->lr_irq[k] < VIRQS;   /* (an LPI is never active) */
        q->on = q->active ? (int8_t)v->id : -1;
        if ((lr & LR_PENDING) && v->lr_latch[k])
            q->latch = 1;               /* (not taken yet; a level is pending by its line) */
        if (v->lr_irq[k] >= 32)
            v->vm->hot[v->lr_irq[k] / 64] |= 1UL << v->lr_irq[k] % 64;
    }
    v->nlr_used = 0;
}

/* Rainyday x86-64: /dev/kvm's in-kernel PIC, IOAPIC and PIT (ticket 0166):
   KVM_CREATE_IRQCHIP and KVM_CREATE_PIT2, what QEMU's default
   (kernel-irqchip=on, libvirt's) and Firecracker use. The local APICs are
   kvm_lapic.c's, as in the split mode.

   - PIC: the two 8259s, as QEMU's i8259 (ports 0x20/0x21, 0xA0/0xA1,
     ELCR 0x4D0/0x4D1). The master's output is vCPU 0's ExtINT, taken
     when its LINT0 is in ExtINT mode (or its APIC off).
   - IOAPIC: 24 pins at its MMIO page (0xFEC00000), version 0x11; a level
     pin's remote IRR cleared by the local APIC's EOI of its vector.
   - PIT: the 8254's three channels (ports 0x40-0x43) and port 0x61
     (channel 2's gate and output, as KVM_PIT_SPEAKER_DUMMY asks).
     Channel 0's output is GSI 0: an edge at each period, looked at
     before each entry and by a halted vCPU's timed sleep. Missed periods
     are not made up in a burst.
   - GSI routing: a GSI may have several entries (QEMU's: PIC and IOAPIC
     pins, MSIs); KVM_IRQ_LINE, irqfds and the PIT raise a GSI through it.

   All of it under the big lock; port I/O and the IOAPIC's MMIO handled
   at the exit, never reaching the VMM. No guest memory is touched. */
#include <stdint.h>
#include "kvm_x86.h"
#include "../../errno.h"
#include "../../kmalloc.h"
#include "../../uaccess.h"
#include "../../lib/string.h"

/* ---- the PIC ---- */

static int priority(struct kvm_pic_state *s, uint8_t mask)
{
    if (!mask)
        return 8;
    int p = 0;
    while (!(mask & (1 << ((p + s->priority_add) & 7))))
        p++;
    return p;
}

/* the pin it would raise now, or -1 */
static int pic_get_irq(struct kvm_pic_state *s, int master)
{
    int p = priority(s, s->irr & ~s->imr);
    if (p == 8)
        return -1;
    uint8_t mask = s->isr;
    if (s->special_mask)
        mask &= ~s->imr;
    if (s->special_fully_nested_mode && master)
        mask &= ~(1 << 2);
    if (p < priority(s, mask))
        return (p + s->priority_add) & 7;
    return -1;
}

static void pic_set_irq1(struct kvm_pic_state *s, int irq, int level)
{
    uint8_t mask = (uint8_t)(1 << irq);
    if (s->elcr & mask) {               /* level */
        if (level) {
            s->irr |= mask;
            s->last_irr |= mask;
        } else {
            s->irr &= ~mask;
            s->last_irr &= ~mask;
        }
    } else {                            /* edge */
        if (level) {
            if (!(s->last_irr & mask))
                s->irr |= mask;
            s->last_irr |= mask;
        } else {
            s->last_irr &= ~mask;
        }
    }
}

static void pic_update(struct kvm_vm *vm)
{
    pic_set_irq1(&vm->pic[0], 2, pic_get_irq(&vm->pic[1], 0) >= 0);
    int out = pic_get_irq(&vm->pic[0], 1) >= 0;
    if (out && !vm->pic_out && vm->nvcpu && vm->vcpu[0]) {
        struct kvm_vcpu *v = vm->vcpu[0];
        if (v->mp_state == 3)
            v->mp_state = 0;            /* (it looks at its flags itself: vcpu_wait) */
        kvm_kick(v);
    }
    vm->pic_out = (uint8_t)out;
}

static void pic_intack(struct kvm_pic_state *s, int irq)
{
    if (s->auto_eoi) {
        if (s->rotate_on_auto_eoi)
            s->priority_add = (uint8_t)((irq + 1) & 7);
    } else {
        s->isr |= (uint8_t)(1 << irq);
    }
    if (!(s->elcr & (1 << irq)))
        s->irr &= (uint8_t)~(1 << irq);
}

int pic_pending(struct kvm_vm *vm)
{
    return vm->full && vm->pic_out;
}

int pic_ack(struct kvm_vm *vm)
{
    struct kvm_pic_state *m = &vm->pic[0], *sl = &vm->pic[1];
    int irq = pic_get_irq(m, 1), vec;
    if (irq >= 0) {
        pic_intack(m, irq);
        if (irq == 2) {
            int irq2 = pic_get_irq(sl, 0);
            if (irq2 >= 0)
                pic_intack(sl, irq2);
            else
                irq2 = 7;               /* (spurious) */
            vec = sl->irq_base + irq2;
        } else {
            vec = m->irq_base + irq;
        }
    } else {
        vec = m->irq_base + 7;          /* (spurious) */
    }
    pic_update(vm);
    return vec & 0xFF;
}

static void pic_reset(struct kvm_pic_state *s)
{
    uint8_t elcr = s->elcr, mask = s->elcr_mask;
    memset(s, 0, sizeof *s);
    s->elcr = elcr;
    s->elcr_mask = mask;
}

static void pic_write(struct kvm_vm *vm, struct kvm_pic_state *s, int a0, uint8_t val, int master)
{
    if (!a0) {
        if (val & 0x10) {               /* ICW1 */
            pic_reset(s);
            s->init_state = 1;
            s->init4 = val & 1;
        } else if (val & 0x08) {        /* OCW3 */
            if (val & 0x04)
                s->poll = 1;
            if (val & 0x02)
                s->read_reg_select = val & 1;
            if (val & 0x40)
                s->special_mask = (val >> 5) & 1;
        } else {                        /* OCW2 */
            int cmd = val >> 5, irq;
            switch (cmd) {
            case 0:
            case 4:
                s->rotate_on_auto_eoi = (uint8_t)(cmd >> 2);
                break;
            case 1:
            case 5: {
                int p = priority(s, s->isr);
                if (p != 8) {
                    irq = (p + s->priority_add) & 7;
                    s->isr &= (uint8_t)~(1 << irq);
                    if (cmd == 5)
                        s->priority_add = (uint8_t)((irq + 1) & 7);
                }
                break;
            }
            case 3:
                s->isr &= (uint8_t)~(1 << (val & 7));
                break;
            case 6:
                s->priority_add = (uint8_t)((val + 1) & 7);
                break;
            case 7:
                irq = val & 7;
                s->isr &= (uint8_t)~(1 << irq);
                s->priority_add = (uint8_t)((irq + 1) & 7);
                break;
            }
        }
    } else {
        switch (s->init_state) {
        case 0:
            s->imr = val;
            break;
        case 1:
            s->irq_base = val & 0xF8;
            s->init_state = 2;
            break;
        case 2:
            s->init_state = s->init4 ? 3 : 0;
            break;
        case 3:
            s->special_fully_nested_mode = (val >> 4) & 1;
            s->auto_eoi = (val >> 1) & 1;
            s->init_state = 0;
            break;
        }
    }
    (void)master;
    pic_update(vm);
}

static uint8_t pic_read(struct kvm_vm *vm, struct kvm_pic_state *s, int a0, int master)
{
    uint8_t r;
    if (s->poll) {
        int irq = pic_get_irq(s, master);
        if (irq >= 0) {
            pic_intack(s, irq);
            r = (uint8_t)(irq | 0x80);
        } else {
            r = 0;
        }
        s->poll = 0;
        pic_update(vm);
        return r;
    }
    if (!a0)
        return s->read_reg_select ? s->isr : s->irr;
    return s->imr;
}

static void pic_set_irq(struct kvm_vm *vm, int irq, int level)
{
    pic_set_irq1(&vm->pic[irq >> 3], irq & 7, level);
    pic_update(vm);
}

/* ---- the IOAPIC ---- */

#define RTE_MASKED     (1ull << 16)
#define RTE_LEVEL      (1ull << 15)
#define RTE_REMOTE_IRR (1ull << 14)
#define RTE_LOGICAL    (1ull << 11)

static int ioapic_deliver(struct kvm_vm *vm, int pin)
{
    uint64_t e = vm->ioapic.redirtbl[pin];
    int level = (e & RTE_LEVEL) != 0;
    int n = lapic_irq(vm, (e & RTE_LOGICAL) != 0, (uint32_t)(e >> 56), (int)((e >> 8) & 7), (int)(e & 0xFF), level);
    if (level && n)
        vm->ioapic.redirtbl[pin] |= RTE_REMOTE_IRR;
    return n;
}

static int ioapic_set_irq(struct kvm_vm *vm, int pin, int level)
{
    uint32_t bit = 1u << pin;
    uint64_t e = vm->ioapic.redirtbl[pin];
    int old = (vm->ioapic_level & bit) != 0, r = 1;
    vm->ioapic_level = level ? vm->ioapic_level | bit : vm->ioapic_level & ~bit;
    if (!(e & RTE_LEVEL)) {             /* edge: a rising one */
        if (level && !old && !(e & RTE_MASKED))
            r = ioapic_deliver(vm, pin);
        vm->ioapic.irr &= ~bit;
        return r;
    }
    if (!level) {
        vm->ioapic.irr &= ~bit;
        return 1;
    }
    vm->ioapic.irr |= bit;
    if (!(e & RTE_MASKED) && !(e & RTE_REMOTE_IRR))
        r = ioapic_deliver(vm, pin);
    else
        r = 0;                          /* (coalesced, or masked) */
    return r;
}

void ioapic_eoi(struct kvm_vm *vm, int vector)
{
    if (!vm->full)
        return;
    for (int pin = 0; pin < 24; pin++) {
        uint64_t e = vm->ioapic.redirtbl[pin];
        if ((int)(e & 0xFF) != vector || !(e & RTE_LEVEL) || !(e & RTE_REMOTE_IRR))
            continue;
        vm->ioapic.redirtbl[pin] &= ~RTE_REMOTE_IRR;
        if ((vm->ioapic.irr & (1u << pin)) && !(e & RTE_MASKED))
            ioapic_deliver(vm, pin);    /* (still raised: again) */
    }
}

int ioapic_mmio(struct kvm_vm *vm, uint64_t gpa, int write, uint32_t *val)
{
    if (!vm->full || gpa < vm->ioapic.base_address || gpa >= vm->ioapic.base_address + 0x100)
        return 0;
    uint32_t off = (uint32_t)(gpa - vm->ioapic.base_address) & 0xFC;
    struct kvm_ioapic_state *s = &vm->ioapic;
    if (off == 0x00) {
        if (write)
            s->ioregsel = *val & 0xFF;
        else
            *val = s->ioregsel;
        return 1;
    }
    if (off != 0x10) {
        if (!write)
            *val = 0;
        return 1;
    }
    uint32_t r = s->ioregsel;
    if (!write) {
        if (r == 0)
            *val = s->id << 24;
        else if (r == 1)
            *val = 0x11 | (23u << 16);  /* (version 0x11, 24 entries: as KVM's) */
        else if (r == 2)
            *val = s->id << 24;
        else if (r >= 0x10 && r < 0x10 + 48)
            *val = (uint32_t)(s->redirtbl[(r - 0x10) / 2] >> (32 * ((r - 0x10) & 1)));
        else
            *val = 0;
        return 1;
    }
    if (r == 0) {
        s->id = (*val >> 24) & 0xF;
    } else if (r >= 0x10 && r < 0x10 + 48) {
        int pin = (int)(r - 0x10) / 2;
        uint64_t e = s->redirtbl[pin], keep = RTE_REMOTE_IRR | (1ull << 12);     /* (read-only: remote IRR, delivery status) */
        if ((r - 0x10) & 1)
            e = (e & 0xFFFFFFFFull) | ((uint64_t)*val << 32);
        else
            e = (e & ~0xFFFFFFFFull & ~keep) | ((uint64_t)*val & ~keep) | (e & keep);
        if (!(e & RTE_LEVEL))
            e &= ~RTE_REMOTE_IRR;
        s->redirtbl[pin] = e;
        if ((e & RTE_LEVEL) && !(e & RTE_MASKED) && !(e & RTE_REMOTE_IRR) && (s->irr & (1u << pin)))
            ioapic_deliver(vm, pin);    /* (unmasked with the line raised) */
    }
    return 1;
}

/* ---- the PIT ---- */

#define PIT_HZ 1193182ull

static uint64_t pit_ticks(struct kvm_pit_channel_state *c, uint64_t now)
{
    uint64_t ns = now > (uint64_t)c->count_load_time ? now - (uint64_t)c->count_load_time : 0;
    return ns / 1000000000ull * PIT_HZ + ns % 1000000000ull * PIT_HZ / 1000000000ull;
}

static uint32_t pit_count(struct kvm_pit_channel_state *c, uint64_t now)
{
    uint64_t d = pit_ticks(c, now), n = c->count ? c->count : 0x10000;
    switch (c->mode) {
    case 0: case 1: case 4: case 5:
        return (uint32_t)((n - d) & 0xFFFF);
    case 3:
        return (uint32_t)(n - ((2 * d) % n));
    default:
        return (uint32_t)(n - (d % n));
    }
}

static int pit_out(struct kvm_pit_channel_state *c, uint64_t now)
{
    uint64_t d = pit_ticks(c, now), n = c->count ? c->count : 0x10000;
    switch (c->mode) {
    default:
    case 0:
        return d >= n;
    case 1:
        return d < n;
    case 2:
        return (d % n) != 0 || d == 0;
    case 3:
        return (d % n) < ((n + 1) >> 1);
    case 4: case 5:
        return d != n;
    }
}

/* channel 0's next edge: from its load, the period (modes 2, 3) or once (0, 4) */
static void pit_schedule(struct kvm_vm *vm, uint64_t now)
{
    struct kvm_pit_channel_state *c = &vm->pit.channels[0];
    uint64_t n = c->count ? c->count : 0x10000;
    uint64_t period = n * 1000000000ull / PIT_HZ;
    vm->pit_irq_due = 0;
    if (!vm->pit_on || !period)
        return;
    uint64_t start = (uint64_t)c->count_load_time;
    if (c->mode == 2 || c->mode == 3) {
        if (period < 100000)
            period = 100000;            /* (not faster than 10 kHz: a guest may not flood the host) */
        uint64_t k = now > start ? (now - start) / period + 1 : 1;
        vm->pit_irq_due = start + k * period;
    } else if (c->mode == 0 || c->mode == 4) {
        uint64_t due = start + period;
        if (due > now)
            vm->pit_irq_due = due;
    }
}

void pit_check(struct kvm_vm *vm, uint64_t now)
{
    if (!vm->pit_on || !vm->pit_irq_due || now < vm->pit_irq_due)
        return;
    kvm_set_gsi(vm, 0, 1);              /* (an edge: up and down) */
    kvm_set_gsi(vm, 0, 0);
    pit_schedule(vm, now);
}

static void pit_load(struct kvm_vm *vm, int ch, uint32_t val, uint64_t now)
{
    struct kvm_pit_channel_state *c = &vm->pit.channels[ch];
    c->count = val ? val : 0x10000;
    c->count_load_time = (int64_t)now;
    if (ch == 0)
        pit_schedule(vm, now);
}

static void pit_latch(struct kvm_pit_channel_state *c, uint64_t now)
{
    if (!c->count_latched) {
        c->latched_count = (uint16_t)pit_count(c, now);
        c->count_latched = c->rw_mode;
    }
}

static void pit_write(struct kvm_vm *vm, int port, uint8_t val, uint64_t now)
{
    if (port == 3) {
        int ch = val >> 6;
        if (ch == 3) {                  /* read-back */
            for (int i = 0; i < 3; i++) {
                struct kvm_pit_channel_state *c = &vm->pit.channels[i];
                if (!(val & (2 << i)))
                    continue;
                if (!(val & 0x20))
                    pit_latch(c, now);
                if (!(val & 0x10) && !c->status_latched) {
                    c->status = (uint8_t)((pit_out(c, now) << 7) | (c->rw_mode << 4) | (c->mode << 1) | c->bcd);
                    c->status_latched = 1;
                }
            }
            return;
        }
        struct kvm_pit_channel_state *c = &vm->pit.channels[ch];
        int access = (val >> 4) & 3;
        if (!access) {
            pit_latch(c, now);
            return;
        }
        c->rw_mode = (uint8_t)access;
        c->read_state = c->write_state = (uint8_t)access;
        c->mode = (val >> 1) & 7;
        if (c->mode > 5)
            c->mode -= 4;               /* (6, 7: 2, 3) */
        c->bcd = val & 1;
        return;
    }
    struct kvm_pit_channel_state *c = &vm->pit.channels[port];
    switch (c->write_state) {
    default:
    case 1:                             /* LSB */
        pit_load(vm, port, val, now);
        break;
    case 2:                             /* MSB */
        pit_load(vm, port, (uint32_t)val << 8, now);
        break;
    case 3:                             /* word: low first */
        c->write_latch = val;
        c->write_state = 4;
        break;
    case 4:
        pit_load(vm, port, c->write_latch | ((uint32_t)val << 8), now);
        c->write_state = 3;
        break;
    }
}

static uint8_t pit_read(struct kvm_vm *vm, int port, uint64_t now)
{
    struct kvm_pit_channel_state *c = &vm->pit.channels[port];
    if (c->status_latched) {
        c->status_latched = 0;
        return c->status;
    }
    if (c->count_latched) {
        uint8_t r;
        switch (c->count_latched) {
        default:
        case 1:
            r = (uint8_t)c->latched_count;
            c->count_latched = 0;
            break;
        case 2:
            r = (uint8_t)(c->latched_count >> 8);
            c->count_latched = 0;
            break;
        case 3:
            r = (uint8_t)c->latched_count;
            c->count_latched = 4;
            break;
        case 4:
            r = (uint8_t)(c->latched_count >> 8);
            c->count_latched = 0;
            break;
        }
        return r;
    }
    uint32_t n = pit_count(c, now);
    switch (c->read_state) {
    default:
    case 1:
        return (uint8_t)n;
    case 2:
        return (uint8_t)(n >> 8);
    case 3:
        c->read_state = 4;
        return (uint8_t)n;
    case 4:
        c->read_state = 3;
        return (uint8_t)(n >> 8);
    }
}

int pic_port(struct kvm_vm *vm, int port, int in, uint32_t *val)
{
    if (!vm->full)
        return 0;
    uint8_t v8 = (uint8_t)*val;
    switch (port) {
    case 0x20: case 0x21: case 0xA0: case 0xA1: {
        int i = port >= 0xA0;
        if (in)
            *val = pic_read(vm, &vm->pic[i], port & 1, !i);
        else
            pic_write(vm, &vm->pic[i], port & 1, v8, !i);
        return 1;
    }
    case 0x4D0: case 0x4D1: {
        struct kvm_pic_state *s = &vm->pic[port & 1];
        if (in)
            *val = s->elcr;
        else
            s->elcr = v8 & s->elcr_mask;
        return 1;
    }
    }
    if (!vm->pit_on)
        return 0;
    uint64_t now = clock_ns();
    if (port >= 0x40 && port <= 0x43) {
        if (in)
            *val = port == 0x43 ? 0xFF : pit_read(vm, port - 0x40, now);
        else
            pit_write(vm, port - 0x40, v8, now);
        return 1;
    }
    if (port == 0x61) {                 /* channel 2's gate (bit 0), the speaker's data (1), its output (5) */
        struct kvm_pit_channel_state *c = &vm->pit.channels[2];
        if (in) {
            *val = (uint32_t)(c->gate | ((vm->pit.flags & 2) ? 2 : 0) | (pit_out(c, now) << 5) |
                              ((now / 15000) & 1) << 4);       /* (bit 4: the refresh toggle, 15 us) */
        } else {
            int gate = v8 & 1;
            if (gate && !c->gate && c->mode != 0 && c->mode != 4)
                c->count_load_time = (int64_t)now;      /* (a rising gate starts it again: 1, 2, 3, 5) */
            c->gate = (uint8_t)gate;
            vm->pit.flags = (vm->pit.flags & ~2u) | ((v8 & 2) ? 2u : 0);
        }
        return 1;
    }
    return 0;
}

/* ---- GSIs ---- */

int kvm_set_gsi(struct kvm_vm *vm, uint32_t gsi, int level)
{
    int r = -1;
    for (int i = 0; i < vm->nroutes; i++) {
        struct kvm_route *e = &vm->route[i];
        if (e->gsi != gsi)
            continue;
        int k = 0;
        if (e->type == 2) {
            if (level)
                k = (int)lapic_msi(vm, e->addr_lo, e->data);
        } else if (vm->full && e->chip < 2) {
            pic_set_irq(vm, e->chip * 8 + e->pin, level);
            k = 1;
        } else if (vm->full && e->chip == 2) {
            k = ioapic_set_irq(vm, e->pin, level);
        }
        r = r < k ? k : r;
    }
    return r < 0 ? 0 : r;
}

/* Linux's default routing: GSI 0-15 to both PICs' pins and the IOAPIC's,
   16-23 to the IOAPIC's (QEMU sets its own over it) */
static void default_routes(struct kvm_vm *vm)
{
    int n = 0;
    for (uint32_t g = 0; g < 24; g++) {
        if (g < 16) {
            vm->route[n] = (struct kvm_route){ .gsi = g, .type = 1, .chip = (uint8_t)(g >> 3), .pin = (uint8_t)(g & 7) };
            n++;
        }
        vm->route[n] = (struct kvm_route){ .gsi = g, .type = 1, .chip = 2, .pin = (uint8_t)g };
        n++;
    }
    vm->nroutes = n;
}

void irqchip_create(struct kvm_vm *vm)
{
    vm->kapic = vm->full = 1;
    memset(vm->pic, 0, sizeof vm->pic);
    vm->pic[0].elcr_mask = 0xF8;
    vm->pic[1].elcr_mask = 0xDE;
    memset(&vm->ioapic, 0, sizeof vm->ioapic);
    vm->ioapic.base_address = 0xFEC00000;
    for (int i = 0; i < 24; i++)
        vm->ioapic.redirtbl[i] = RTE_MASKED;
    default_routes(vm);
}

struct kvm_irq_routing_entry {
    uint32_t gsi, type, flags, pad;
    union {
        struct { uint32_t irqchip, pin; } irqchip;
        struct { uint32_t address_lo, address_hi, data, devid; } msi;
        uint32_t pad8[8];
    } u;
};

long kvm_set_gsi_routing(struct kvm_vm *vm, uint64_t arg)
{
    uint32_t h[2];
    if (copy_from_user(h, arg, 8))
        return -EFAULT;
    if (h[0] > KVM_ROUTES || h[1])
        return -EINVAL;
    if (!vm->kapic)
        return h[0] ? -ENXIO : 0;
    /* (not a static buffer: a copy may sleep, and another VM's ioctl run meanwhile) */
    struct kvm_route *nr = h[0] ? kmalloc((uint64_t)h[0] * sizeof *nr) : 0;
    if (h[0] && !nr)
        return -ENOMEM;
    long err = 0;
    for (uint32_t i = 0; i < h[0] && !err; i++) {
        struct kvm_irq_routing_entry e;
        if (copy_from_user(&e, arg + 8 + (uint64_t)i * sizeof e, sizeof e)) {
            err = -EFAULT;
            break;
        }
        if (e.gsi >= KVM_GSIS || e.flags) {
            err = -EINVAL;
            break;
        }
        memset(&nr[i], 0, sizeof nr[i]);
        nr[i].gsi = e.gsi;
        if (e.type == 2) {
            if (e.u.msi.address_hi) {
                err = -EINVAL;
                break;
            }
            nr[i].type = 2;
            nr[i].addr_lo = e.u.msi.address_lo;
            nr[i].data = e.u.msi.data;
        } else if (e.type == 1 && vm->full && e.u.irqchip.irqchip <= 2 &&
                   e.u.irqchip.pin < (e.u.irqchip.irqchip == 2 ? 24u : 8u)) {
            nr[i].type = 1;
            nr[i].chip = (uint8_t)e.u.irqchip.irqchip;
            nr[i].pin = (uint8_t)e.u.irqchip.pin;
        } else {
            err = -EINVAL;              /* (split: MSI routes only, the PIC and IOAPIC are the VMM's) */
        }
    }
    if (!err) {
        if (h[0])
            memcpy(vm->route, nr, (uint64_t)h[0] * sizeof nr[0]);
        vm->nroutes = (int)h[0];
    }
    kfree(nr);
    return err;
}

/* ---- the ioctls ---- */

#define KIOC(dir, nr, size) (((uint64_t)(dir) << 30) | ((uint64_t)(size) << 16) | (0xAEu << 8) | (nr))
#define KVM_GET_IRQCHIP     KIOC(3, 0x62, 520)
#define KVM_SET_IRQCHIP     KIOC(2, 0x63, 520)
#define KVM_IRQ_LINE_STATUS KIOC(3, 0x67, 8)
#define KVM_CREATE_PIT2     KIOC(1, 0x77, 64)
#define KVM_GET_PIT2        KIOC(2, 0x9f, 112)
#define KVM_SET_PIT2        KIOC(1, 0xa0, 112)

struct kvm_irqchip_k {
    uint32_t chip_id, pad;
    union {
        uint8_t dummy[512];
        struct kvm_pic_state pic;
        struct kvm_ioapic_state ioapic;
    } u;
};

long irqchip_ioctl(struct kvm_vm *vm, uint64_t req, uint64_t arg)
{
    switch (req) {
    case KVM_GET_IRQCHIP:
    case KVM_SET_IRQCHIP: {
        if (!vm->full)
            return -ENXIO;
        /* (not a static buffer: a copy may sleep, and another VM's state be put in it meanwhile) */
        struct kvm_irqchip_k *c = kmalloc(sizeof *c);
        if (!c)
            return -ENOMEM;
        long err = 0;
        if (copy_from_user(c, arg, sizeof *c)) {
            err = -EFAULT;
        } else if (c->chip_id > 2) {
            err = -EINVAL;
        } else if (req == KVM_GET_IRQCHIP) {
            memset(&c->u, 0, sizeof c->u);
            if (c->chip_id < 2)
                c->u.pic = vm->pic[c->chip_id];
            else
                c->u.ioapic = vm->ioapic;
            err = copy_to_user(arg, c, sizeof *c) ? -EFAULT : 0;
        } else if (c->chip_id < 2) {
            uint8_t mask = vm->pic[c->chip_id].elcr_mask;
            vm->pic[c->chip_id] = c->u.pic;
            vm->pic[c->chip_id].elcr_mask = mask;       /* (fixed by the chip) */
            vm->pic[c->chip_id].elcr &= mask;
            pic_update(vm);
        } else if (c->u.ioapic.base_address & 0xFFF) {
            err = -EINVAL;
        } else {
            vm->ioapic = c->u.ioapic;
            vm->ioapic.irr &= 0xFFFFFF;
        }
        kfree(c);
        return err;
    }
    case KVM_IRQ_LINE_STATUS: {
        uint32_t l[2];
        if (copy_from_user(l, arg, 8))
            return -EFAULT;
        if (!vm->kapic)
            return -ENXIO;
        if (l[0] >= KVM_GSIS)
            return -EINVAL;
        int32_t st = kvm_set_gsi(vm, l[0], l[1] != 0);
        return copy_to_user(arg, &st, 4) ? -EFAULT : 0;
    }
    case KVM_CREATE_PIT2: {
        uint32_t cfg[16];
        if (copy_from_user(cfg, arg, sizeof cfg))
            return -EFAULT;
        if (!vm->full)
            return -ENXIO;
        if (vm->pit_on)
            return -EEXIST;
        if (cfg[0] & ~1u)
            return -EINVAL;             /* (KVM_PIT_SPEAKER_DUMMY: port 0x61 here, as it is anyway) */
        memset(&vm->pit, 0, sizeof vm->pit);
        uint64_t now = clock_ns();
        for (int i = 0; i < 3; i++) {
            vm->pit.channels[i].gate = i != 2;
            vm->pit.channels[i].mode = 0;
            vm->pit.channels[i].count = 0x10000;
            vm->pit.channels[i].count_load_time = (int64_t)now;
        }
        vm->pit_on = 1;
        vm->pit_irq_due = 0;            /* (channel 0 counts from a guest's load) */
        return 0;
    }
    case KVM_GET_PIT2:
        if (!vm->pit_on)
            return -ENXIO;
        return copy_to_user(arg, &vm->pit, sizeof vm->pit) ? -EFAULT : 0;
    case KVM_SET_PIT2: {
        struct kvm_pit_state2 p;
        if (copy_from_user(&p, arg, sizeof p))
            return -EFAULT;
        if (!vm->pit_on)
            return -ENXIO;
        for (int i = 0; i < 3; i++) {
            struct kvm_pit_channel_state *c = &p.channels[i];
            if (c->mode > 5 || c->rw_mode > 3 || c->read_state > 4 || c->write_state > 4 || c->count > 0x10000)
                return -EINVAL;
        }
        vm->pit = p;
        pit_schedule(vm, clock_ns());
        return 0;
    }
    }
    return -ENOTTY;
}

/* Rainyday aarch64: a guest's Interrupt Translation Service (vgic.c; ARM IHI
   0069, chapter 5): its devices' message interrupts. A message is a device's
   number and an event's; the guest's commands, in a ring in its memory, say
   which interrupt (an LPI, from 8192 on) and which CPU (by a "collection")
   that is. The maps are kept here, not in the tables the guest gives for
   them; its property table (each LPI's priority and whether it is on) is
   read when a command says it changed. Under the big lock. */
#include <stdint.h>
#include "../../errno.h"
#include "../../kmalloc.h"
#include "../../uaccess.h"
#include "../../lib/string.h"
#include "kvm_arm.h"

#define NCOL 32
#define NDEV 64
#define VALID (1UL << 63)

struct kvm_its {
    uint64_t gpa;                       /* ~0: not said yet */
    uint64_t cbaser, cwriter, creadr, baser[2];
    uint32_t on;
    struct { uint8_t used, cpu; } col[NCOL];
    struct { uint8_t used; uint32_t id; } dev[NDEV];
    struct { uint8_t used, col; uint32_t dev, event, intid; } lpi[NVLPI];       /* virq(VIRQS + i) is its state */
};

int vits_create(struct kvm_vm *vm)
{
    if (vm->its)
        return -EEXIST;
    if (!(vm->its = kzalloc(sizeof *vm->its)))
        return -ENOMEM;
    vm->its->gpa = ~0ULL;
    return 0;
}

void vits_free(struct kvm_vm *vm)
{
    if (vm->its)
        kfree(vm->its);
}

static void reset(struct kvm_vm *vm)
{
    uint64_t gpa = vm->its->gpa;
    memset(vm->its, 0, sizeof *vm->its);
    vm->its->gpa = gpa;
    memset(vm->spi + VIRQS, 0, NVLPI * sizeof *vm->spi);
}

long vits_attr(struct kvm_vm *vm, int what, uint32_t group, uint64_t attr, uint64_t arg)
{
    if (group == 0 && attr == 4) {      /* where it lies */
        uint64_t a;
        if (what == 2)
            return 0;
        if (what == 1)
            return copy_to_user(arg, &vm->its->gpa, 8) ? -EFAULT : 0;
        if (copy_from_user(&a, arg, 8))
            return -EFAULT;
        if (vm->its->gpa != ~0ULL)
            return -EEXIST;
        if ((a & 0xFFFF) || a >> 40)
            return a & 0xFFFF ? -EINVAL : -E2BIG;
        vm->its->gpa = a;
        return 0;
    }
    if (group == 4 && (attr == 0 || attr == 4)) {       /* start; reset */
        if (what == 1)
            return -ENXIO;
        if (what == 0 && attr == 4)
            reset(vm);
        return 0;
    }
    return -ENXIO;
}

int vits_intid(struct kvm_vm *vm, int i) { return (int)vm->its->lpi[i].intid; }

/* an LPI's CPU, by its collection; 0xFF: none */
static void aim(struct kvm_vm *vm, int i)
{
    struct kvm_its *s = vm->its;
    int c = s->lpi[i].col;
    vm->spi[VIRQS + i].target = s->col[c].used ? s->col[c].cpu : 0xFF;
}

/* its byte in the guest's property table: the priority, and bit 0: on */
static void configure(struct kvm_vcpu *v, int i)
{
    struct virq *q = &v->vm->spi[VIRQS + i];
    uint8_t b = 0;
    uint64_t base = v->propbaser & 0x000FFFFFFFFFF000UL;
    uint32_t n = v->vm->its->lpi[i].intid - 8192;
    if (n >> ((v->propbaser & 31) + 1) || !base || kvm_gpa_read(v, base + n, &b, 1) < 0)
        b = 0;
    q->enabled = b & 1;
    q->prio = b & 0xF8;
    vgic_told(v->vm, VIRQS + i);
}

static int find(struct kvm_its *s, uint32_t dev, uint32_t event)
{
    for (int i = 0; i < NVLPI; i++)
        if (s->lpi[i].used && s->lpi[i].event == event && s->lpi[i].dev == dev)
            return i;
    return -1;
}

static void discard(struct kvm_vm *vm, int i)
{
    memset(&vm->its->lpi[i], 0, sizeof vm->its->lpi[i]);
    memset(&vm->spi[VIRQS + i], 0, sizeof vm->spi[0]);
    vm->spi[VIRQS + i].on = -1;
}

/* a device's message; -ENODEV: nothing is mapped to it */
int vits_msi(struct kvm_vm *vm, uint32_t dev, uint32_t event)
{
    struct kvm_its *s = vm->its;
    int i = s && s->on ? find(s, dev, event) : -1;
    if (i < 0)
        return -ENODEV;
    vm->spi[VIRQS + i].latch = 1;
    vgic_told(vm, VIRQS + i);
    return 0;
}

static void command(struct kvm_vcpu *v, const uint64_t *c)
{
    struct kvm_vm *vm = v->vm;
    struct kvm_its *s = vm->its;
    uint32_t dev = (uint32_t)(c[0] >> 32), event = (uint32_t)c[1], intid = (uint32_t)(c[1] >> 32);
    int col = (int)(c[2] & 0xFFFF), op = (int)(c[0] & 0xFF), i;
    uint64_t cpu = c[2] >> 16 & 0xFFFFFFFF;
    int known = -1, room = -1;
    switch (op) {
    case 0x08:                          /* MAPD: a device, or no more */
        for (i = 0; i < NDEV; i++) {
            if (s->dev[i].used && s->dev[i].id == dev)
                known = i;
            else if (!s->dev[i].used)
                room = i;
        }
        for (i = 0; known >= 0 && i < NVLPI; i++)       /* (its old events forgotten either way) */
            if (s->lpi[i].used && s->lpi[i].dev == dev)
                discard(vm, i);
        if (known < 0)
            known = room;
        if (known >= 0) {
            s->dev[known].used = c[2] >> 63;
            s->dev[known].id = dev;
        }
        return;
    case 0x09:                          /* MAPC: a collection to a CPU */
        if (col >= NCOL || cpu >= KVM_VCPUS)
            return;
        s->col[col].used = c[2] >> 63;
        s->col[col].cpu = (uint8_t)cpu;
        for (i = 0; i < NVLPI; i++)
            if (s->lpi[i].used && s->lpi[i].col == col)
                aim(vm, i);
        return;
    case 0x0B:                          /* MAPI: the event's number is the LPI's */
        intid = event;                  /* fall through */
    case 0x0A:                          /* MAPTI */
        for (i = 0; i < NDEV; i++)
            if (s->dev[i].used && s->dev[i].id == dev)
                known = i;
        if (known < 0 || col >= NCOL || intid < 8192 || intid > 0xFFFF)
            return;
        if ((i = find(s, dev, event)) < 0)
            for (i = 0; i < NVLPI && s->lpi[i].used; i++)
                ;
        if (i == NVLPI)
            return;
        discard(vm, i);
        s->lpi[i].used = 1;
        s->lpi[i].col = (uint8_t)col;
        s->lpi[i].dev = dev;
        s->lpi[i].event = event;
        s->lpi[i].intid = intid;
        vm->spi[VIRQS + i].edge = 1;
        aim(vm, i);
        configure(v, i);
        return;
    case 0x0D:                          /* INVALL: a collection's properties read again */
        for (i = 0; i < NVLPI; i++)
            if (s->lpi[i].used && s->lpi[i].col == col)
                configure(v, i);
        return;
    case 0x0E:                          /* MOVALL: what is pending on one CPU goes to another */
        for (i = 0; i < NVLPI; i++)
            if (s->lpi[i].used && vm->spi[VIRQS + i].target == cpu && (c[3] >> 16 & 0xFFFFFFFF) < KVM_VCPUS)
                vm->spi[VIRQS + i].target = (uint8_t)(c[3] >> 16);
        return;
    case 0x01: case 0x03: case 0x04: case 0x0C: case 0x0F:
        if ((i = find(s, dev, event)) < 0)
            return;
        if (op == 0x01 && col < NCOL) { /* MOVI: to another collection */
            s->lpi[i].col = (uint8_t)col;
            aim(vm, i);
            vgic_told(vm, VIRQS + i);
        } else if (op == 0x03) {        /* INT: as if the device had sent it */
            vm->spi[VIRQS + i].latch = 1;
            vgic_told(vm, VIRQS + i);
        } else if (op == 0x04) {        /* CLEAR */
            vm->spi[VIRQS + i].latch = 0;
        } else if (op == 0x0C) {        /* INV */
            configure(v, i);
        } else if (op == 0x0F) {
            discard(vm, i);
        }
        return;
    }
    /* (SYNC: all is done when it is read) */
}

static void commands(struct kvm_vcpu *v)
{
    struct kvm_its *s = v->vm->its;
    uint64_t base = s->cbaser & 0x000FFFFFFFFFF000UL, size = ((s->cbaser & 0xFF) + 1) * 4096;
    if (!s->on || !(s->cbaser & VALID))
        return;
    uint64_t to = s->cwriter & 0xFFFE0;
    if (to >= size)
        return;
    while (s->creadr != to) {
        uint64_t c[4];
        if (kvm_gpa_read(v, base + s->creadr, c, 32) < 0) {
            s->creadr = to;             /* (no memory there: nothing to be done) */
            return;
        }
        command(v, c);
        s->creadr = (s->creadr + 32) % size;
    }
}

/* a table's address register: the fields that are the guest's to write; its
   kind and an entry's size are not, and no two-level tables */
#define BASER_WRITE 0xBF00FFFFFFFFFFFFUL
static uint64_t baser_kind(int i) { return (i == 0 ? 1UL : 4UL) << 56 | 7UL << 48; }

/* by words, as vgic.c's; off within its two frames */
int vits_mmio(struct kvm_vcpu *v, uint64_t gpa, int write, uint32_t *val)
{
    struct kvm_its *s = v->vm->its;
    if (!s || s->gpa == ~0ULL || gpa < s->gpa || gpa - s->gpa >= 0x20000)
        return 0;
    uint32_t off = (uint32_t)(gpa - s->gpa);
    uint64_t *r = 0, fixed = 0;
    switch (off & ~7u) {
    case 0x0000:
        if (off == 0 && write) {
            s->on = *val & 1;
            commands(v);
            return 1;
        }
        fixed = s->on | 1UL << 31 | 0x4B00043BUL << 32;         /* CTLR: nothing under way; IIDR */
        break;
    /* TYPER: LPIs; 8 bytes an event; 16 bits of event and of device; CPUs by their number */
    case 0x0008: fixed = 1 | 7 << 4 | 15 << 8 | 15 << 13; break;
    case 0x0080: r = &s->cbaser; break;
    case 0x0088: r = &s->cwriter; break;
    case 0x0090: fixed = s->creadr; break;
    case 0x0100: case 0x0108: r = &s->baser[(off & 8) / 8]; break;
    case 0xFFE8: fixed = 0x3B; break;   /* PIDR2: architecture 3 */
    }
    int sh = off & 4 ? 32 : 0;
    if (!write) {
        uint64_t x = r ? *r : fixed;
        if (r && r != &s->cbaser && r != &s->cwriter)
            x = (x & BASER_WRITE) | baser_kind((off & 8) / 8);
        *val = (uint32_t)(x >> sh);
        return 1;
    }
    if (!r)
        return 1;
    *r = (*r & ~(0xFFFFFFFFUL << sh)) | (uint64_t)*val << sh;
    if (r == &s->cbaser)
        s->creadr = 0, s->cwriter = 0;
    if (r == &s->cwriter && !sh)
        commands(v);
    return 1;
}

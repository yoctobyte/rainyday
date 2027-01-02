/* Rainyday aarch64: /dev/kvm, Linux's KVM interface for arm64 (tickets
   0166, 0167), for a CPU whose EL2 is ours: the machine was entered there
   (boot.S), and hyp.S stayed behind. The kernel itself runs at EL1; each
   entry into a guest goes through hyp.S, which swaps EL1's registers.

   What a guest has: up to 16 CPUs (64-bit only), started by PSCI, 40 bits of
   physical address, the generic timers, FP and SIMD, a GIC of the
   machine's own version, 3 or 2 (vgic.c; 2: 8 CPUs at most). Not:
   SVE, SME, pointer authentication, a PMU, breakpoints, EL2: its ID
   registers say so (id_reg), and what it tries of them is undefined to it.

   Its memory is its VMM's: 4 KiB pages, mapped into the second translation
   stage as the guest touches them, each frame pinned until the entry goes.

   Locking: ioctls run under the big lock. KVM_RUN lets it go only for the
   entry itself, as a return to user mode does. */
#include <stdint.h>
#include "../../kvm.h"
#include "../../fs.h"
#include "../../proc.h"
#include "../../mm.h"
#include "../../errno.h"
#include "../../kmalloc.h"
#include "../../kprintf.h"
#include "../../uaccess.h"
#include "../../lib/string.h"
#include "../../lib/fdt.h"
#include "asm/smp.h"
#include "asm/io.h"
#include "asm/clock.h"
#include "asm/cpu.h"
#include "arm64.h"
#include "kvm_arm.h"
#include "../../nospec.h"

uint64_t clock_ns(void);

#define O_RDWR 2
#define KVM_MEM_LOG_DIRTY_PAGES 1u
#define KVM_MEM_READONLY        2u
#define IPA_BITS 40
#define PSTATE_RESET 0x3C5              /* EL1h, all masked */

extern char hyp_start[], hyp_end[];

int kvm_nlr, kvm_nap;
volatile uint8_t *kvm_gich;
static uint64_t gicv_pa;                /* (a GICv2) the CPU interface the hardware has for guests */
static const char *why = "not probed";  /* 0: guests can be run */
static uint64_t hyp_pgd, hyp_tcr;
static int vtimer_irq, maint_irq;
static uint8_t vmid_used[256];
static uint8_t vt_active[MAXCPU];       /* the virtual timer's interrupt is active in the real GIC there */

/* ---- EL2's own memory: hyp.S and the vCPUs' pages, each at its physical address ---- */

#define HYP_TEXT (0x3UL | 1UL << 6 | 1UL << 7 | 3UL << 8 | 1UL << 10)                   /* read only */
#define HYP_DATA (0x3UL | 1UL << 6 | 3UL << 8 | 1UL << 10 | 1UL << 54)                  /* not executable */
#define PT_ADDR  0x0000FFFFFFFFF000UL

static int hyp_map(uint64_t pa, uint64_t attr)
{
    uint64_t *t = P2V(hyp_pgd);
    for (int s = 39; s > 12; s -= 9) {
        uint64_t *e = &t[pa >> s & 511];
        if (!*e) {
            uint64_t f = frame_alloc();
            if (!f)
                return -ENOMEM;
            dsb_ishst();
            *e = f | 3;
        }
        t = P2V(*e & PT_ADDR);
    }
    t[pa >> 12 & 511] = pa | attr;
    dsb_ish();
    return 0;
}

/* a vCPU's page: never unmapped there again, but kept for the next one */
static uint64_t ctx_free;

static struct hyp_ctx *ctx_new(void)
{
    uint64_t pa = ctx_free;
    if (pa) {
        ctx_free = *(uint64_t *)P2V(pa);
    } else {
        if (!(pa = frame_alloc()))
            return 0;
        if (hyp_map(pa, HYP_DATA) < 0) {
            frame_free(pa);
            return 0;
        }
    }
    memset(P2V(pa), 0, PAGE_SIZE);
    return P2V(pa);
}

static void ctx_put(struct hyp_ctx *c)
{
    memset(c, 0, sizeof *c);
    *(uint64_t *)c = ctx_free;
    ctx_free = V2P(c);
}

static long hyp_init(void) { return hyp_call_el1(HYP_INIT, hyp_pgd, hyp_tcr, 0xFF); }
static void hyp_off(void) { hyp_call_el1(HYP_OFF, 0, 0, 0); }

static void nothing(int user) { (void)user; }   /* (that it came was enough: the guest is out) */

static void probe(void)
{
    static int done;
    if (done)
        return;
    done = 1;
    uint64_t pa = read_sysreg(id_aa64mmfr0_el1) & 0xF;
    if (!boot_el2) {
        why = "the machine was not entered at EL2";
        return;
    }
    if (pa < 2) {
        why = "less than 40 bits of physical address";
        return;
    }
    static const char *const v2[] = { "arm,cortex-a15-gic", "arm,gic-400", "arm,cortex-a7-gic" };
    int gic = fdt_find(0, "arm,gic-v3"), gic2 = gic < 0;        /* (it is not started yet) */
    for (unsigned i = 0; i < sizeof v2 / sizeof v2[0] && gic < 0; i++)
        gic = fdt_find(0, v2[i]);
    uint64_t gich, size = 0, vsize = 0;
    if (gic < 0 || (gic2 && (fdt_reg(gic, 2, &gich, &size) < 0 || fdt_reg(gic, 3, &gicv_pa, &vsize) < 0 ||
                             size < 0x140 || vsize < GICV_SIZE || (gicv_pa & (PAGE_SIZE - 1))))) {
        why = "the interrupt controller has nothing for guests";
        return;
    }
    if (!(hyp_pgd = frame_alloc())) {
        why = "no memory";
        return;
    }
    if (pa > 5)
        pa = 5;                         /* (48 bits: these tables' most) */
    hyp_tcr = 1UL << 31 | 1UL << 23 | pa << 16 | 3 << 12 | 1 << 10 | 1 << 8 | (64 - 48);
    for (uint64_t p = image_phys(hyp_start); p < image_phys(hyp_end); p += PAGE_SIZE)
        if (hyp_map(p, HYP_TEXT) < 0) {
            why = "no memory";
            return;
        }
    uint64_t vtr = (uint64_t)hyp_init();        /* (ICH_VTR_EL2) */
    hyp_off();                          /* (on at the first guest: enter) */
    if (gic2) {
        if (!(kvm_gich = ioremap(gich, size))) {
            why = "no memory";
            return;
        }
        vtr = readl(kvm_gich + 4) & 0x3F;       /* GICH_VTR */
    }
    kvm_nlr = (int)(vtr & (gic2 ? 0x3F : 0x1F)) + 1;
    if (kvm_nlr > 16)
        kvm_nlr = 16;
    int pre = (int)(vtr >> 26 & 7) + 1;
    kvm_nap = gic2 ? 0 : pre <= 5 ? 1 : pre == 6 ? 2 : 4;
    int level;
    vtimer_irq = fdt_irq(fdt_find(0, "arm,armv8-timer"), 2, &level);
    if (vtimer_irq < 16 || vtimer_irq > 31)
        vtimer_irq = 27;
    maint_irq = fdt_irq(gic, 0, &level);
    if (maint_irq < 16 || maint_irq > 31)
        maint_irq = 25;                 /* (PPI 9, what the base architecture recommends) */
    irq_percpu(vtimer_irq, nothing);
    irq_percpu(maint_irq, nothing);
    why = 0;
}

/* ---- the second stage: the guest's physical memory, 4 KiB pages of the VMM's.
   40 bits from level 1: two tables side by side ---- */

#define S2_VALID 1UL
#define S2_READ  (1UL << 6)
#define S2_WRITE (1UL << 7)
#define S2_PAGE  (0x3UL | 0xF << 2 | 3UL << 8 | 1UL << 10)      /* write-back, inner shareable, accessed */
#define S2_DEVICE (0x3UL | 1 << 2 | 1UL << 10 | 1UL << 54)      /* nGnRE, accessed, not executable */

static uint64_t *s2_leaf(struct kvm_vm *vm, uint64_t gpa, int make)
{
    uint64_t *t = P2V(vm->root);
    uint64_t *e = &t[gpa >> 30 & 1023];
    for (int s = 21;; s -= 9) {
        if (!(*e & S2_VALID)) {
            uint64_t f = make ? frame_alloc() : 0;
            if (!f)
                return 0;
            dsb_ishst();                /* (the empty table seen before the way to it) */
            *e = f | 3;
        }
        e = (uint64_t *)P2V(*e & PT_ADDR) + (gpa >> s & 511);
        if (s == 12)
            return e;
    }
}

static uint64_t vttbr(struct kvm_vm *vm) { return vm->root | (uint64_t)vm->vmid << 48; }

void kvm_kick(struct kvm_vcpu *v)
{
    if (v->in_guest && v->cpu >= 0 && v->cpu != cpu_index())
        ipi_send(v->cpu, IPI_RESCHED);  /* (any interrupt: out) */
    if (v->blocked)
        wakeup(v);
}

/* every vCPU out of the guest; none goes in again before the big lock is
   let go: entries may be taken away then, and s2_forget comes after */
static void s2_stop(struct kvm_vm *vm)
{
    for (int i = 0; i < vm->nvcpu; i++) {
        struct kvm_vcpu *v = vm->vcpu[i];
        if (!v || !v->in_guest)
            continue;
        kvm_kick(v);
        while (v->in_guest)
            cpu_relax();
    }
}

static void s2_forget(struct kvm_vm *vm)
{
    dsb_ish();
    hyp_call_el1(HYP_TLBI, vttbr(vm), 0, 0);
}

static void s2_drop(struct kvm_vm *vm, uint64_t *e)
{
    uint64_t pa = *e & PT_ADDR;
    *e = 0;
    vm->mapped--;
    if (frame_is_ram(pa))               /* (not: gicv_map's) */
        frame_unpin(pa);
}

/* the walk below a table of n entries, each of 1 << s bytes: the pages in [lo, hi) let go; the tables too if all */
static void s2_clear(struct kvm_vm *vm, uint64_t *t, int n, int s, uint64_t base, uint64_t lo, uint64_t hi, int all)
{
    for (int i = 0; i < n; i++) {
        uint64_t a = base + ((uint64_t)i << s);
        if (a >= hi || a + (1UL << s) <= lo || !(t[i] & S2_VALID))
            continue;
        if (s == 12) {
            s2_drop(vm, &t[i]);
            continue;
        }
        s2_clear(vm, P2V(t[i] & PT_ADDR), 512, s - 9, a, lo, hi, all);
        if (all) {
            frame_free(t[i] & PT_ADDR);
            t[i] = 0;
        }
    }
}

static void s2_unmap(struct kvm_vm *vm, uint64_t gpa, uint64_t size)
{
    s2_stop(vm);
    s2_clear(vm, P2V(vm->root), 1024, 30, 0, gpa, gpa + size, 0);
    s2_forget(vm);
}

static struct kvm_slot *slot_of(struct kvm_vm *vm, uint64_t gpa)
{
    for (int i = 0; i < KVM_SLOTS; i++) {
        struct kvm_slot *s = &vm->slot[i];
        if (s->used && gpa >= s->gpa && gpa - s->gpa < s->size)
            return s;
    }
    return 0;
}

/* gpa's page made present from its slot's memory (write: the guest wrote).
   0: mapped (the access again); 1: MMIO (no slot, or a write to a read-only
   one); <0: the VMM's memory is not there. As x86-64's ept_map_one */
static int s2_map_one(struct kvm_vcpu *v, uint64_t gpa, int write)
{
    struct kvm_vm *vm = v->vm;
    struct kvm_slot *s = slot_of(vm, gpa);
    if (!s || (write && (s->flags & KVM_MEM_READONLY)))
        return 1;
    uint64_t hva = s->hva + (PAGE_ROUND_DOWN(gpa) - s->gpa);
    struct vma *a = uvm_find(current, hva);
    if (!a || !(a->prot & PROT_READ) || (a->flags & VMA_IO))
        return -EFAULT;
    int w = (a->prot & PROT_WRITE) && !(a->flags & VMA_NOWRITE) && !(s->flags & KVM_MEM_READONLY);
    if (write && !w)
        return -EFAULT;
    if (uvm_fault_wait(current, hva, w) != 0)        /* (may sleep: the slot looked up again below) */
        return -EFAULT;
    s = slot_of(vm, gpa);
    if (!s || s->hva + (PAGE_ROUND_DOWN(gpa) - s->gpa) != hva || current->mm != vm->mm)
        return 0;                       /* (changed meanwhile: the access again) */
    uint64_t pa = PAGE_ROUND_DOWN(uvm_lookup(current, hva));
    if (!pa || !frame_is_ram(pa))
        return -EFAULT;
    uint64_t *e = s2_leaf(vm, gpa, 1);
    if (!e)
        return -ENOMEM;
    if (*e & S2_VALID) {                /* (another vCPU mapped it meanwhile) */
        if ((*e & PT_ADDR) == pa && (!write || (*e & S2_WRITE)))
            return 0;
        s2_stop(vm);                    /* (a different frame now: the old one let go) */
        s2_drop(vm, e);
        s2_forget(vm);
    }
    /* a guest with its MMU off, as it starts, reads memory past the caches */
    DC_LINES("civac", P2V(pa), PAGE_SIZE);
    __asm__ volatile ("ic ialluis\n\tdsb ish\n\tisb" ::: "memory");
    frame_pin(pa);                      /* (let go when the entry goes) */
    vm->mapped++;
    *e = pa | S2_PAGE | S2_READ | (w ? S2_WRITE : 0);
    dsb_ishst();
    return 0;
}

/* (a GICv2) is gpa the guest's CPU interface? The hardware's own then, mapped there: 1 */
static int gicv_map(struct kvm_vcpu *v, uint64_t gpa)
{
    struct kvm_vm *vm = v->vm;
    if (vm->vgic != 2 || !vm->vgic_ready || gpa < vm->redist_gpa || gpa - vm->redist_gpa >= GICV_SIZE)
        return 0;
    uint64_t *e = s2_leaf(vm, gpa, 1);
    if (!e)
        return -ENOMEM;
    if (*e & S2_VALID) {
        if ((*e & PT_ADDR) == gicv_pa + PAGE_ROUND_DOWN(gpa - vm->redist_gpa))
            return 1;                   /* (another vCPU mapped it meanwhile) */
        s2_stop(vm);
        s2_drop(vm, e);
        s2_forget(vm);
    }
    vm->mapped++;
    *e = (gicv_pa + PAGE_ROUND_DOWN(gpa - vm->redist_gpa)) | S2_DEVICE | S2_READ | S2_WRITE;
    dsb_ishst();
    return 1;
}

/* and the rest of its aligned block of 16 pages, best-effort: a guest
   touches its memory in order */
static int s2_fault(struct kvm_vcpu *v, uint64_t gpa, int write)
{
    int r = s2_map_one(v, gpa, write);
    if (r != 0)
        return r;
    uint64_t base = gpa & ~(16 * PAGE_SIZE - 1);
    for (uint64_t g = base; g < base + 16 * PAGE_SIZE; g += PAGE_SIZE) {
        struct kvm_slot *s = slot_of(v->vm, g);
        if (!s || s != slot_of(v->vm, gpa))
            continue;
        uint64_t *e = s2_leaf(v->vm, g, 0);
        if (!e || !(*e & S2_VALID))
            s2_map_one(v, g, 0);
    }
    return 0;
}

int kvm_gpa_read(struct kvm_vcpu *v, uint64_t gpa, void *buf, uint64_t n)
{
    while (n) {
        struct kvm_slot *s = slot_of(v->vm, gpa);
        if (!s)
            return -1;
        uint64_t take = s->size - (gpa - s->gpa);
        if (take > n)
            take = n;
        if (copy_from_user(buf, s->hva + (gpa - s->gpa), take))
            return -1;
        gpa += take;
        buf = (uint8_t *)buf + take;
        n -= take;
    }
    return 0;
}

static long set_memory(struct kvm_vm *vm, uint64_t arg)
{
    struct { uint32_t slot, flags; uint64_t gpa, size, hva; } m;
    if (copy_from_user(&m, arg, sizeof m))
        return -EFAULT;
    if (m.slot >= KVM_SLOTS || (m.flags & ~(KVM_MEM_LOG_DIRTY_PAGES | KVM_MEM_READONLY)) ||
        ((m.gpa | m.size | m.hva) & (PAGE_SIZE - 1)))
        return -EINVAL;
    struct kvm_slot *s = &vm->slot[array_index_nospec(m.slot, KVM_SLOTS)];
    if (m.size == 0) {                  /* deleted */
        if (s->used)
            s2_unmap(vm, s->gpa, s->size);
        memset(s, 0, sizeof *s);
        return 0;
    }
    if (m.gpa + m.size < m.gpa || m.gpa + m.size > 1UL << IPA_BITS || m.hva + m.size < m.hva || m.hva + m.size > USER_TOP)
        return -EINVAL;
    for (int i = 0; i < KVM_SLOTS; i++) {
        struct kvm_slot *o = &vm->slot[i];
        if (i != (int)m.slot && o->used && m.gpa < o->gpa + o->size && o->gpa < m.gpa + m.size)
            return -EEXIST;
    }
    int same = s->used && s->gpa == m.gpa && s->size == m.size && s->hva == m.hva;
    if (s->used && !(same && s->flags == m.flags))
        s2_unmap(vm, s->gpa, s->size);
    *s = (struct kvm_slot){ 1, m.flags, m.gpa, m.size, m.hva };
    return 0;
}

/* ---- timers ---- */

int kvm_timer_line(struct kvm_vcpu *v, int physical)
{
    uint64_t ctl = physical ? v->cntp_ctl : v->c->cntv_ctl, at = physical ? v->cntp_cval : v->c->cntv_cval;
    uint64_t now = cycles() - (physical ? 0 : v->vm->cntvoff);
    return (ctl & 3) == 1 && now >= at;
}

/* the clock's time of the next one due; 0: none on */
static uint64_t timer_next(struct kvm_vcpu *v)
{
    uint64_t best = 0;
    for (int p = 0; p < 2; p++) {
        uint64_t ctl = p ? v->cntp_ctl : v->c->cntv_ctl, at = p ? v->cntp_cval : v->c->cntv_cval;
        uint64_t now = cycles() - (p ? 0 : v->vm->cntvoff), hz = read_sysreg(cntfrq_el0);
        if ((ctl & 3) != 1)
            continue;
        uint64_t left = at > now ? at - now : 0;
        if (left / hz > 3600)
            left = hz * 3600;           /* (far off: looked at again then) */
        uint64_t t = clock_ns() + left / hz * 1000000000UL + left % hz * 1000000000UL / hz + 1;
        if (!best || t < best)
            best = t;
    }
    return best;
}

/* ---- what the guest is told of its CPU: the ID registers, op0 3, op1 0,
   CRn 0, CRm 1..7 ---- */

#define F(b) (0xFUL << (b))

static uint64_t id_full(int crm, int op2)
{
    switch (crm << 4 | op2) {
    case 0x40: {                        /* PFR0: 64-bit EL0 and EL1; FP, SIMD, CSV2, CSV3 */
        uint64_t r = read_sysreg(id_aa64pfr0_el1) & (F(16) | F(20) | F(60));
        return r | 0x11 | (uint64_t)(ID_FIELD(id_aa64pfr0_el1, 56) != 0) << 56;         /* (CSV2 1: no SCXTNUM_ELx) */
    }
    case 0x41: return read_sysreg(id_aa64pfr1_el1) & (F(0) | F(4));     /* BT, SSBS */
    case 0x50: return 6;                /* DFR0: v8 debug, of which nothing works; no PMU */
    case 0x60: return read_sysreg(id_aa64isar0_el1) & ~F(24);           /* (no TME) */
    case 0x61: return read_sysreg(id_aa64isar1_el1) & ~(F(4) | F(8) | F(24) | F(28) | F(60)); /* (no pointer authentication, LS64) */
    case 0x62: return read_sysreg(s3_0_c0_c6_2) & (F(4) | F(20) | F(28));       /* ISAR2: RPRES, BC, CLRBHB */
    case 0x70: {                        /* MMFR0: 40 bits; no second stage of its own, FGT, ECV */
        uint64_t r = read_sysreg(id_aa64mmfr0_el1) & (F(4) | F(8) | F(12) | F(16) | F(20) | F(24) | F(28) | F(44));
        return r | 2;
    }
    case 0x71: {                        /* MMFR1: the access and dirty flags by hardware, but no table flag */
        uint64_t r = read_sysreg(id_aa64mmfr1_el1) & (F(0) | F(12) | F(20) | F(36) | F(44) | F(48));
        return (r & 15) > 2 ? (r & ~F(0)) | 2 : r;
    }
    case 0x72: return read_sysreg(s3_0_c0_c7_2) & ~(F(24) | F(40) | F(56));     /* MMFR2: not NV, FWB, EVT */
    }
    return 0;                           /* (32-bit ones, SVE's, SME's, those to come) */
}

#define PFR0_GIC F(24)

static uint64_t id_reg(struct kvm_vm *vm, int crm, int op2)
{
    uint64_t r = id_full(crm, op2) - vm->id_less[(crm - 1) * 8 + op2];
    return crm == 4 && op2 == 0 && vm->vgic == 3 ? r | 1UL << 24 : r;
}

/* the VMM takes features away (as from another machine's guest), or writes
   what it read. More than there is, or once the guest has looked: refused */
static int id_set(struct kvm_vm *vm, int crm, int op2, uint64_t x)
{
    uint64_t full = id_full(crm, op2), pfr0 = crm == 4 && op2 == 0;
    if (pfr0)
        x &= ~PFR0_GIC;                 /* (by the interrupt controller there is, whatever it says) */
    for (int b = 0; b < 64; b += 4) {
        uint64_t have = full >> b & 15, want = x >> b & 15;
        /* (fields where 15 is "none": as they are) */
        int is_signed = (pfr0 && (b == 16 || b == 20)) || (crm == 7 && op2 == 0 && (b == 24 || b == 28));
        if (want > have || (is_signed && want != have) || (pfr0 && b < 8 && want != have))
            return -EINVAL;
    }
    uint64_t *less = &vm->id_less[(crm - 1) * 8 + op2];
    if (vm->ran && full - x != *less)
        return -EBUSY;
    *less = full - x;
    return 0;
}

/* ---- registers for the VMM ---- */

#define ENC(op0, op1, n, m, op2) ((op0) << 14 | (op1) << 11 | (n) << 7 | (m) << 3 | (op2))
#define REG_ARM64 0x6000000000000000UL
#define REG_U32   0x0020000000000000UL
#define REG_U64   0x0030000000000000UL
#define REG_U128  0x0040000000000000UL
#define REG_CORE  0x0010U
#define REG_SYS   0x0013U
#define REG_FW    0x0014U

static const struct { uint16_t enc, at; } sysregs[] = {
    { ENC(3, 0, 1, 0, 0), S_SCTLR }, { ENC(3, 0, 1, 0, 2), S_CPACR },
    { ENC(3, 0, 2, 0, 0), S_TTBR0 }, { ENC(3, 0, 2, 0, 1), S_TTBR1 }, { ENC(3, 0, 2, 0, 2), S_TCR },
    { ENC(3, 0, 5, 1, 0), S_AFSR0 }, { ENC(3, 0, 5, 1, 1), S_AFSR1 }, { ENC(3, 0, 5, 2, 0), S_ESR },
    { ENC(3, 0, 6, 0, 0), S_FAR }, { ENC(3, 0, 7, 4, 0), S_PAR }, { ENC(3, 0, 10, 2, 0), S_MAIR },
    { ENC(3, 0, 10, 3, 0), S_AMAIR }, { ENC(3, 0, 12, 0, 0), S_VBAR }, { ENC(3, 0, 13, 0, 1), S_CONTEXTIDR },
    { ENC(3, 0, 13, 0, 4), S_TPIDR1 }, { ENC(3, 0, 14, 1, 0), S_CNTKCTL }, { ENC(3, 2, 0, 0, 0), S_CSSELR },
    { ENC(3, 3, 13, 0, 2), S_TPIDR0 }, { ENC(3, 3, 13, 0, 3), S_TPIDRRO },
};
#define NSYSREGS (int)(sizeof sysregs / sizeof sysregs[0])

uint64_t kvm_mpidr(int id) { return 1UL << 31 | (uint64_t)(id >> 4) << 8 | (uint64_t)(id & 15); }

/* a system register by its number in the interface; -ENOENT: not one of these */
static int sys_one(struct kvm_vcpu *v, uint32_t enc, uint64_t *val, int set)
{
    for (int i = 0; i < NSYSREGS; i++)
        if (sysregs[i].enc == enc) {
            if (set)
                v->c->sys[sysregs[i].at] = *val;
            else
                *val = v->c->sys[sysregs[i].at];
            return 0;
        }
    uint64_t fixed;
    switch (enc) {
    /* (the virtual timer's CVAL and CNT have each other's numbers: the interface's old mistake) */
    case ENC(3, 3, 14, 3, 1):
        if (set)
            v->c->cntv_ctl = *val & 3;
        else
            *val = v->c->cntv_ctl;
        return 0;
    case ENC(3, 3, 14, 0, 2):
        if (set)
            v->c->cntv_cval = *val;
        else
            *val = v->c->cntv_cval;
        return 0;
    case ENC(3, 3, 14, 3, 2):
        if (set)
            v->vm->cntvoff = cycles() - *val;
        else
            *val = cycles() - v->vm->cntvoff;
        return 0;
    case ENC(3, 3, 14, 2, 1):
        if (set)
            v->cntp_ctl = *val & 3;
        else
            *val = v->cntp_ctl;
        return 0;
    case ENC(3, 3, 14, 2, 2):
        if (set)
            v->cntp_cval = *val;
        else
            *val = v->cntp_cval;
        return 0;
    case ENC(2, 0, 0, 2, 2):            /* MDSCR_EL1: but for one bit it would switch on the kernel's own breakpoints */
        if (set)
            v->c->sys[S_MDSCR] = *val & 1 << 12;
        else
            *val = v->c->sys[S_MDSCR];
        return 0;
    case ENC(3, 0, 0, 0, 0): fixed = read_sysreg(midr_el1); break;
    case ENC(3, 0, 0, 0, 5): fixed = kvm_mpidr(v->id); break;
    case ENC(3, 0, 0, 0, 6): fixed = read_sysreg(revidr_el1); break;
    case ENC(3, 1, 0, 0, 1): fixed = read_sysreg(clidr_el1); break;
    case ENC(3, 3, 0, 0, 1): fixed = read_sysreg(ctr_el0); break;
    default:
        if ((enc & ~0x3Fu) != ENC(3, 0, 0, 0, 0) || !(enc >> 3 & 7))
            return -ENOENT;
        if (set)
            return id_set(v->vm, (int)(enc >> 3 & 7), (int)(enc & 7), *val);
        fixed = id_reg(v->vm, (int)(enc >> 3 & 7), (int)(enc & 7));
    }
    if (set)
        return *val == fixed ? 0 : -EINVAL;
    *val = fixed;
    return 0;
}

/* those only read, or the timers', for the list */
static const uint16_t more_regs[] = {
    ENC(2, 0, 0, 2, 2),
    ENC(3, 3, 14, 3, 1), ENC(3, 3, 14, 0, 2), ENC(3, 3, 14, 3, 2), ENC(3, 3, 14, 2, 1), ENC(3, 3, 14, 2, 2),
    ENC(3, 0, 0, 0, 0), ENC(3, 0, 0, 0, 5), ENC(3, 0, 0, 0, 6), ENC(3, 1, 0, 0, 1), ENC(3, 3, 0, 0, 1),
};
#define NMORE (int)(sizeof more_regs / sizeof more_regs[0])

/* the core registers, by their place in Linux's struct kvm_regs (in words):
   user_pt_regs (x0..x30, sp, pc, pstate), sp_el1, elr_el1, spsr[5], the FP */
static void *core_at(struct kvm_vcpu *v, uint32_t off, int *len)
{
    *len = 8;
    if (off < 248)
        return off & 7 ? 0 : &v->c->x[off / 8];
    switch (off) {
    case 248: return &v->c->sys[S_SP0];
    case 256: return &v->c->pc;
    case 264: return &v->c->pstate;
    case 272: return &v->c->sys[S_SP1];
    case 280: return &v->c->sys[S_ELR1];
    case 288: return &v->c->sys[S_SPSR1];
    case 296: case 304: case 312: case 320: return &v->spsr_32[(off - 296) / 8];
    case 848: *len = 4; return &v->fp.fpsr;
    case 852: *len = 4; return &v->fp.fpcr;
    }
    *len = 16;
    return off >= 336 && off < 848 && !(off & 15) ? &v->fp.v[(off - 336) / 8] : 0;
}

static long one_reg(struct kvm_vcpu *v, uint64_t arg, int set)
{
    struct { uint64_t id, addr; } r;
    if (copy_from_user(&r, arg, sizeof r))
        return -EFAULT;
    if ((r.id & 0xFF00000000000000UL) != REG_ARM64)
        return -EINVAL;
    uint32_t kind = (uint32_t)(r.id >> 16 & 0xFFFF), low = (uint32_t)(r.id & 0xFFFF);
    int len = 1 << (r.id >> 52 & 15);
    if (kind == REG_CORE) {
        int want;
        void *p = core_at(v, low * 4, &want);
        uint64_t b[2] = { 0, 0 };
        if (!p)
            return -ENOENT;
        if (want != len)
            return -EINVAL;
        if (!set)
            return copy_to_user(r.addr, p, (uint64_t)len) ? -EFAULT : 0;
        if (copy_from_user(b, r.addr, (uint64_t)len))
            return -EFAULT;
        if (p == &v->c->pstate) {       /* (never a state of EL2's, nor a 32-bit one) */
            uint64_t m = b[0] & 0x1F;
            if (b[0] >> 32 || (m != 0 && m != 4 && m != 5))
                return -EINVAL;
        }
        memcpy(p, b, (uint64_t)len);
        return 0;
    }
    uint64_t x = 0;
    if (len != 8)
        return -ENOENT;
    if (set && copy_from_user(&x, r.addr, 8))
        return -EFAULT;
    long e = -ENOENT;
    if (kind == REG_SYS) {
        e = sys_one(v, low, &x, set);
    } else if (kind == REG_FW && low == 0) {    /* PSCI's version */
        e = set && x != 0x10000 ? -EINVAL : 0;
        x = 0x10000;
    }
    return e ? e : !set && copy_to_user(r.addr, &x, 8) ? -EFAULT : 0;
}

static long reg_list(uint64_t arg)
{
    uint64_t n, have = 0, room;
    if (copy_from_user(&room, arg, 8))
        return -EFAULT;
    n = 31 + 5 + 5 + 32 + 2 + (uint64_t)NSYSREGS + (uint64_t)NMORE + 7 * 8 + 1;
    if (copy_to_user(arg, &n, 8))
        return -EFAULT;
    if (room < n)
        return -E2BIG;
#define PUT(id) do { uint64_t i_ = REG_ARM64 | (id); \
        if (copy_to_user(arg + 8 + 8 * have++, &i_, 8)) return -EFAULT; } while (0)
    for (uint32_t off = 0; off < 328; off += 8)
        PUT(REG_U64 | REG_CORE << 16 | off / 4);
    for (uint32_t off = 336; off < 848; off += 16)
        PUT(REG_U128 | REG_CORE << 16 | off / 4);
    PUT(REG_U32 | REG_CORE << 16 | 848 / 4);
    PUT(REG_U32 | REG_CORE << 16 | 852 / 4);
    for (int i = 0; i < NSYSREGS; i++)
        PUT(REG_U64 | REG_SYS << 16 | sysregs[i].enc);
    for (int i = 0; i < NMORE; i++)
        PUT(REG_U64 | REG_SYS << 16 | more_regs[i]);
    for (uint32_t i = 8; i < 64; i++)
        PUT(REG_U64 | REG_SYS << 16 | ENC(3U, 0U, 0U, 0U, 0U) | i);
    PUT(REG_U64 | REG_FW << 16);
#undef PUT
    return have == n ? 0 : -EIO;
}

/* ---- exits ---- */

enum { GO = 0, OUT_USER = 1 };

static uint64_t reg_get(struct kvm_vcpu *v, int r) { return r == 31 ? 0 : v->c->x[r]; }
static void reg_put(struct kvm_vcpu *v, int r, uint64_t x) { if (r != 31) v->c->x[r] = x; }

/* an exception for the guest's own EL1 */
static void raise(struct kvm_vcpu *v, uint64_t esr, uint64_t far)
{
    struct hyp_ctx *c = v->c;
    uint64_t m = c->pstate & 0x1F;
    c->sys[S_ESR] = esr;
    c->sys[S_FAR] = far;
    c->sys[S_ELR1] = c->pc;
    c->sys[S_SPSR1] = c->pstate;
    c->pc = c->sys[S_VBAR] + (m == 5 ? 0x200 : m == 4 ? 0 : 0x400);
    c->pstate = PSTATE_RESET | (c->pstate & 1 << 22);   /* (PAN as it was) */
}

static void undefined(struct kvm_vcpu *v) { raise(v, 1 << 25, v->c->sys[S_FAR]); }

/* memory that is not there: an external abort */
static void no_memory(struct kvm_vcpu *v, uint64_t esr, uint64_t far)
{
    uint64_t ec = esr >> 26 & 0x3F;     /* (0x20 an instruction's, 0x24 data's, from EL0; one more from EL1) */
    raise(v, (ec | (v->c->pstate & 0xF ? 1 : 0)) << 26 | 1 << 25 | (ec == 0x24 ? esr & 1 << 6 : 0) | 0x10, far);
}

static void vcpu_reset(struct kvm_vcpu *v)
{
    struct hyp_ctx *c = v->c;
    memset(c->x, 0, sizeof c->x);
    memset(c->sys, 0, sizeof c->sys);
    memset(&v->fp, 0, sizeof v->fp);
    memset(v->spsr_32, 0, sizeof v->spsr_32);
    c->pc = 0;
    c->pstate = PSTATE_RESET;
    c->sys[S_SCTLR] = 0x00C50078;       /* the MMU and caches off */
    c->cntv_ctl = c->cntv_cval = 0;
    v->cntp_ctl = v->cntp_cval = 0;
    v->mmio = 0;
    vgic_vcpu_reset(v);
}

static int system_event(struct kvm_vcpu *v, uint32_t type)
{
    for (int i = 0; i < v->vm->nvcpu; i++)
        if (v->vm->vcpu[i]) {
            v->vm->vcpu[i]->off = 1;
            kvm_kick(v->vm->vcpu[i]);
        }
    v->run->exit_reason = KVM_EXIT_SYSTEM_EVENT;
    v->run->system_event.type = type;
    v->run->system_event.ndata = 0;
    return OUT_USER;
}

static int halted(struct kvm_vcpu *v)
{
    v->wfi = 1;                         /* (vcpu_wait, before the next entry) */
    return GO;
}

/* the guest called its firmware: PSCI (ARM DEN 0022) and the calling
   convention's own questions (DEN 0028) */
static int firmware_call(struct kvm_vcpu *v)
{
    uint64_t *x = v->c->x;
    uint32_t fn = (uint32_t)x[0];
    int wide = fn >> 30 & 1;
    uint64_t a = wide ? x[1] : (uint32_t)x[1], b = wide ? x[2] : (uint32_t)x[2], c = wide ? x[3] : (uint32_t)x[3];
    long r = -1;                        /* not supported */
    struct kvm_vcpu *o = 0;
    for (int i = 0; i < KVM_VCPUS; i++)
        if (v->vm->vcpu[i] && (kvm_mpidr(i) & 0xFF00FFFFFFUL) == a)
            o = v->vm->vcpu[i];
    switch (fn) {
    case 0x84000000: r = 0x10000; break;        /* PSCI_VERSION: 1.0 */
    case 0x84000001: case 0xC4000001:           /* CPU_SUSPEND: as WFI */
        x[0] = 0;
        return halted(v);
    case 0x84000002:                            /* CPU_OFF */
        v->off = 1;
        return GO;
    case 0x84000003: case 0xC4000003:           /* CPU_ON: which, where, its x0 */
        if (!o || !o->inited) {
            r = -2;
        } else if (!o->off) {
            r = -4;
        } else {
            vcpu_reset(o);
            o->c->pc = b;
            o->c->x[0] = c;
            o->off = 0;
            kvm_kick(o);
            r = 0;
        }
        break;
    case 0x84000004: case 0xC4000004: r = !o ? -2 : o->off; break;      /* AFFINITY_INFO */
    case 0x84000006: r = 2; break;              /* MIGRATE_INFO_TYPE: nothing to migrate */
    case 0x84000008: return system_event(v, KVM_SYSTEM_EVENT_SHUTDOWN);
    case 0x84000009: return system_event(v, KVM_SYSTEM_EVENT_RESET);
    case 0x8400000A:                            /* PSCI_FEATURES */
        switch ((uint32_t)a) {
        case 0x84000000: case 0x84000001: case 0xC4000001: case 0x84000002: case 0x84000003: case 0xC4000003:
        case 0x84000004: case 0xC4000004: case 0x84000006: case 0x84000008: case 0x84000009: case 0x8400000A:
        case 0x80000000:
            r = 0;
        }
        break;
    case 0x80000000: r = 0x10001; break;        /* SMCCC_VERSION: 1.1 */
    }
    x[0] = (uint64_t)r;
    return GO;
}

/* a system register the guest may not have to itself */
static int sys_trap(struct kvm_vcpu *v, uint64_t esr)
{
    int op0 = (int)(esr >> 20 & 3), op2 = (int)(esr >> 17 & 7), op1 = (int)(esr >> 14 & 7);
    int crn = (int)(esr >> 10 & 15), rt = (int)(esr >> 5 & 31), crm = (int)(esr >> 1 & 15), read = (int)(esr & 1);
    uint64_t x = read ? 0 : reg_get(v, rt);
    if (op0 == 3 && op1 == 0 && crn == 0 && crm >= 1 && crm <= 7 && read) {
        x = id_reg(v->vm, crm, op2);
    } else if (op0 == 3 && op1 == 0 && crn == 12 && crm == 11 && op2 >= 5 && !read && v->vm->vgic_ready) {
        if (op2 == 5)
            vgic_sgi(v, x);             /* (the other two: groups there are not) */
    } else if (op0 == 3 && op1 == 3 && crn == 14 && crm == 2 && op2 <= 2) {     /* the physical timer */
        uint64_t now = cycles();
        if (op2 == 0 && read)
            x = (uint32_t)(v->cntp_cval - now);
        else if (op2 == 0)
            v->cntp_cval = now + (uint64_t)(int64_t)(int32_t)x;
        else if (op2 == 1 && read)
            x = v->cntp_ctl | ((v->cntp_ctl & 1) && now >= v->cntp_cval ? 4 : 0);
        else if (op2 == 1)
            v->cntp_ctl = x & 3;
        else if (read)
            x = v->cntp_cval;
        else
            v->cntp_cval = x;
    } else if (op0 == 3 && op1 == 0 && crn == 1 && crm == 0 && op2 == 1) {      /* ACTLR_EL1: nothing in it */
        x = 0;
    } else if (op0 == 2 && op1 != 1) {  /* debugging: takes what it is told, and does nothing */
        if (crn == 0 && crm == 2 && op2 == 2 && op1 == 0) {     /* (MDSCR_EL1: kept) */
            if (read)
                x = v->c->sys[S_MDSCR];
            else
                v->c->sys[S_MDSCR] = x & 1 << 12;
        }
    } else {
        undefined(v);
        return GO;
    }
    if (read)
        reg_put(v, rt, x);
    v->c->pc += 4;
    return GO;
}

static int ioev_hit(struct kvm_vm *vm, uint64_t addr, int len, uint64_t data)
{
    for (int i = 0; i < KVM_IOEVENTFDS; i++) {
        struct kvm_ioev *e = &vm->ioev[i];
        if (!e->used || e->addr != addr || (e->len && e->len != (uint32_t)len))
            continue;
        uint64_t m = len >= 8 ? ~0UL : (1UL << (8 * len)) - 1;
        if (e->match && (data & m) != (e->datamatch & m))
            continue;
        eventfd_signal(e->ev);
        return 1;
    }
    return 0;
}

static void load_done(struct kvm_vcpu *v, uint64_t x)
{
    int bits = 8 * v->mmio_len;
    if (bits < 64) {
        x &= (1UL << bits) - 1;
        if (v->mmio_sext && x >> (bits - 1))
            x |= ~0UL << bits;
    }
    reg_put(v, v->mmio_reg, v->mmio_wide ? x : (uint32_t)x);
}

static int abort_exit(struct kvm_vcpu *v, uint64_t esr)
{
    int data = (esr >> 26 & 0x3F) == 0x24, walk = esr >> 7 & 1, fsc = (int)(esr & 0x3C);
    uint64_t gpa = (v->c->hpfar & 0xFFFFFFFFF0UL) << 8 | (walk ? 0 : v->c->far & 0xFFF);
    int cache = data && (esr >> 8 & 1), write = data && (esr >> 6 & 1) && !cache;
    if (fsc != 0x04 && fsc != 0x0C) {   /* neither a translation nor a permission fault: the memory's own */
        no_memory(v, esr, v->c->far);
        return GO;
    }
    int r = data && !walk ? gicv_map(v, gpa) : 0;
    if (r)
        return r < 0 ? r : GO;
    r = s2_fault(v, gpa, write);
    if (r <= 0)
        return r;
    if (!data || walk) {                /* no program lies there, no table */
        no_memory(v, esr, v->c->far);
        return GO;
    }
    if (cache) {                        /* (cache maintenance on a device) */
        v->c->pc += 4;
        return GO;
    }
    if (!(esr >> 24 & 1))               /* an instruction whose access the CPU does not describe */
        return -ENOSYS;
    int len = 1 << (esr >> 22 & 3);
    v->mmio_len = len;
    v->mmio_sext = (int)(esr >> 21 & 1);
    v->mmio_reg = (int)(esr >> 16 & 31);
    v->mmio_wide = (int)(esr >> 15 & 1);
    v->c->pc += 4;
    uint64_t x = write ? reg_get(v, v->mmio_reg) : 0;
    if (write && len < 8)
        x &= (1UL << (8 * len)) - 1;
    if (vgic_mmio(v, gpa, len, write, &x)) {
        if (!write)
            load_done(v, x);
        return GO;
    }
    if (write && ioev_hit(v->vm, gpa, len, x))
        return GO;
    v->run->exit_reason = KVM_EXIT_MMIO;
    v->run->mmio.phys_addr = gpa;
    v->run->mmio.len = (uint32_t)len;
    v->run->mmio.is_write = (uint8_t)write;
    memset(v->run->mmio.data, 0, 8);
    if (write)
        memcpy(v->run->mmio.data, &x, 8);
    else
        v->mmio = 1;                    /* (answered at the next KVM_RUN) */
    return OUT_USER;
}

static int handle(struct kvm_vcpu *v)
{
    uint64_t esr = v->c->esr;
    if (v->c->code != HYP_SYNC)
        return GO;                      /* (an interrupt, taken; an SError, the machine's: said by it) */
    switch (esr >> 26 & 0x3F) {
    case 0x01:                          /* WFI (WFE is not trapped) */
        v->c->pc += 4;
        return halted(v);
    case 0x17:                          /* SMC (before it; HVC: after it) */
        v->c->pc += 4;
        return firmware_call(v);
    case 0x16:
        return firmware_call(v);
    case 0x18:
        return sys_trap(v, esr);
    case 0x20: case 0x24:
        return abort_exit(v, esr);
    }
    undefined(v);
    return GO;
}

/* ---- the run loop ---- */

/* into the guest and out of it, with this vCPU's FP registers in */
static int enter(struct kvm_vcpu *v)
{
    struct kvm_vm *vm = v->vm;
    struct hyp_ctx *c = v->c;
    int cpu = cpu_index();
    v->cpu = cpu;
    /* one VM's CPUs may mean different things by one address: what another of them left here goes */
    if (vm->last[cpu] != v->id + 1) {
        if (vm->last[cpu])
            s2_forget(vm);
        vm->last[cpu] = (uint8_t)(v->id + 1);
    }
    vm->ran = 1;
    c->vttbr = vttbr(vm);
    c->cntvoff = vm->cntvoff;
    c->vmpidr = kvm_mpidr(v->id);
    vgic_load(v);
    int act = v->vt_hw || kvm_timer_line(v, 0);
    if (act != vt_active[cpu]) {
        irq_percpu_active(vtimer_irq, act);
        vt_active[cpu] = (uint8_t)act;
    }
    fpu_save(current->arch.fp);
    fpu_restore(&v->fp);
    v->in_guest = 1;
    bkl_unlock();
    if (kvm_gich)
        vgic_hw_in(c);
    while (hyp_call_el1(HYP_RUN, V2P(c), 0, 0) == HYP_COLD) {
        hyp_init();                     /* this CPU's first; or it was off since */
        irq_percpu_on(vtimer_irq);
        irq_percpu_on(maint_irq);
        irq_percpu_active(vtimer_irq, act);
    }
    if (kvm_gich)
        vgic_hw_out(c);
    v->in_guest = 0;
    fpu_save(&v->fp);
    fpu_restore(current->arch.fp);
    if (c->code == HYP_IRQ)             /* (the machine's: taken now, the lock not ours) */
        __asm__ volatile ("msr daifclr, #2\n\tisb\n\tmsr daifset, #2\n\tisb" ::: "memory");
    bkl_lock();
    if (v->vt_hw)                       /* did the guest end it? */
        vt_active[cpu] = 0;
    for (int k = 0; k < v->nlr_used; k++)
        if (v->lr_irq[k] == 27 && c->lr[k] >> 62)
            vt_active[cpu] = 1;
    vgic_store(v);
    return handle(v);
}

/* until the vCPU may run: off, until another starts it; halted, until an
   interrupt it would take. -EINTR for a signal */
static int vcpu_wait(struct kvm_vcpu *v)
{
    for (;;) {
        if (!v->off && (!v->wfi || vgic_any(v))) {
            v->wfi = 0;
            return 0;
        }
        if (signal_pending(current) || v->run->immediate_exit)
            return -EINTR;
        uint64_t tick = 0, due = v->off ? 0 : timer_next(v);
        if (due) {
            uint64_t now = clock_ns(), d = due > now ? due - now : 0;
            tick = ticks_after((int64_t)(d / 1000000000UL), (int64_t)(d % 1000000000UL));
        }
        v->blocked = 1;
        int r = tick ? sleep_until(v, tick) : sleep_on(v);
        v->blocked = 0;
        if (r < 0 && signal_pending(current))
            return -EINTR;
    }
}

static long vcpu_run(struct kvm_vcpu *v)
{
    struct kvm_run *run = v->run;
    if (!v->inited)
        return -ENOEXEC;
    if (v->vm->vgic && (!v->vm->vgic_ready || v->vm->dist_gpa == ~0ULL || v->vm->redist_gpa == ~0ULL))
        return -ENXIO;
    if (v->mmio) {
        uint64_t x;
        memcpy(&x, run->mmio.data, 8);
        load_done(v, x);
        v->mmio = 0;
    }
    for (;;) {
        if (run->immediate_exit || signal_pending(current) || ((v->off || v->wfi) && vcpu_wait(v) < 0)) {
            run->exit_reason = KVM_EXIT_INTR;
            return -EINTR;
        }
        if (this_cpu->need_resched) {
            yield();
            continue;
        }
        int r = enter(v);
        if (r != GO)
            return r < 0 ? r : 0;
    }
}

/* ---- eventfds: a write that signals one, one whose signal interrupts ---- */

static long set_ioeventfd(struct kvm_vm *vm, uint64_t arg)
{
    struct { uint64_t datamatch, addr; uint32_t len; int32_t fd; uint32_t flags; uint8_t pad[36]; } a;
    if (copy_from_user(&a, arg, sizeof a))
        return -EFAULT;
    if ((a.flags & ~5u) || a.len > 8 || (a.len & (a.len - 1)) || a.addr + a.len < a.addr || ((a.flags & 1) && !a.len))
        return -EINVAL;                 /* (1 datamatch, 4 deassign; 2, port I/O: not here) */
    int match = a.flags & 1;
    struct file *ev = fd_get(a.fd);
    if (!ev || ev->kind != FILE_EVENTFD)
        return -EINVAL;
    struct kvm_ioev *slot = 0;
    for (int i = 0; i < KVM_IOEVENTFDS; i++) {
        struct kvm_ioev *e = &vm->ioev[i];
        int same = e->used && e->addr == a.addr && e->len == a.len && e->match == match &&
                   (!match || e->datamatch == a.datamatch);
        if (same && !(a.flags & 4))
            return -EEXIST;
        if (same && e->ev == ev) {
            file_close(e->ev);
            memset(e, 0, sizeof *e);
            return 0;
        }
        if (!e->used && !slot)
            slot = e;
    }
    if (a.flags & 4)
        return -ENOENT;
    if (!slot)
        return -ENOSPC;
    *slot = (struct kvm_ioev){ 1, match, a.len, a.addr, a.datamatch, file_dup(ev) };
    return 0;
}

static void irqfd_deliver(struct kvm_irqfd_ent *q)
{
    if (!eventfd_take(q->ev))
        return;
    struct kvm_route *r = q->vm->route ? &q->vm->route[q->gsi] : 0;
    if (!r)
        vgic_pulse(q->vm, 32 + (int)q->gsi);
    else if (r->used && r->msi)
        vits_msi(q->vm, r->dev, r->event);
    else if (r->used)
        vgic_pulse(q->vm, 32 + (int)r->pin);
}

static int irqfd_bit = -1;
static struct kvm_vm *irqfd_vms[16];

static void irqfd_deferred(void)
{
    for (int k = 0; k < 16; k++)
        for (int i = 0; irqfd_vms[k] && i < KVM_IRQFDS; i++)
            if (irqfd_vms[k]->irqfd[i].used)
                irqfd_deliver(&irqfd_vms[k]->irqfd[i]);
}

/* as x86-64's: under the lock delivered now, else (an interrupt handler) by the deferred pass */
static void irqfd_hook(void *arg)
{
    if (bkl_mine())
        irqfd_deliver(arg);
    else if (irqfd_bit >= 0)
        defer_raise(irqfd_bit);
}

static long set_irqfd(struct kvm_vm *vm, uint64_t arg)
{
    struct { uint32_t fd, gsi, flags, resamplefd; uint8_t pad[16]; } a;
    if (copy_from_user(&a, arg, sizeof a))
        return -EFAULT;
    if (!vm->vgic_ready)
        return -ENXIO;
    struct file *ev = fd_get((long)(int32_t)a.fd);
    if ((a.flags & ~1u) || !ev || ev->kind != FILE_EVENTFD || a.gsi >= KVM_GSIS)
        return -EINVAL;
    struct kvm_irqfd_ent *slot = 0;
    for (int i = 0; i < KVM_IRQFDS; i++) {
        struct kvm_irqfd_ent *q = &vm->irqfd[i];
        if (q->used && q->ev == ev && !(a.flags & 1))
            return -EBUSY;
        if (q->used && q->ev == ev && q->gsi == a.gsi) {        /* taken off */
            eventfd_hook(ev, 0, 0);
            file_close(q->ev);
            memset(q, 0, sizeof *q);
            return 0;
        }
        if (!q->used && !slot)
            slot = q;
    }
    if (a.flags & 1)
        return -ENOENT;
    int k, free = -1;
    for (k = 15; k >= 0 && irqfd_vms[k] != vm; k--)
        if (!irqfd_vms[k])
            free = k;
    if (!slot || (k < 0 && free < 0))
        return -ENOSPC;
    if (irqfd_bit < 0)
        irqfd_bit = defer_register(irqfd_deferred);
    if (eventfd_hook(ev, irqfd_hook, slot) < 0)
        return -EBUSY;
    if (k < 0)
        irqfd_vms[free] = vm;
    *slot = (struct kvm_irqfd_ent){ 1, a.gsi, vm, file_dup(ev) };
    irqfd_deliver(slot);                /* (signalled before: now) */
    return 0;
}

/* which interrupt each GSI (an irqfd's number) is: all of them at once */
static long set_routes(struct kvm_vm *vm, uint64_t arg)
{
    uint32_t h[2];
    if (copy_from_user(h, arg, 8))
        return -EFAULT;
    if (h[0] > KVM_GSIS || h[1])
        return -EINVAL;
    struct kvm_route *r = kzalloc(KVM_GSIS * sizeof *r);
    if (!r)
        return -ENOMEM;
    long err = 0;
    for (uint32_t i = 0; i < h[0] && !err; i++) {
        struct { uint32_t gsi, type, flags, pad, u[8]; } e;
        if (copy_from_user(&e, arg + 8 + (uint64_t)i * sizeof e, sizeof e))
            err = -EFAULT;
        else if (e.gsi >= KVM_GSIS || (e.type != 1 && e.type != 2) || (e.type == 1 && (e.u[0] || e.u[1] >= VIRQS - 32)))
            err = -EINVAL;
        else if (e.type == 1)           /* a line: its pin */
            r[array_index_nospec(e.gsi, KVM_GSIS)] = (struct kvm_route){ 1, 0, e.u[1], 0, 0 };
        else                            /* a message: its address, data and (KVM_MSI_VALID_DEVID) whose */
            r[array_index_nospec(e.gsi, KVM_GSIS)] = (struct kvm_route){ 1, 1, 0, e.flags & 1 ? e.u[3] : 0, e.u[2] };
    }
    if (err) {
        kfree(r);
        return err;
    }
    if (vm->route)
        kfree(vm->route);
    vm->route = r;
    return 0;
}

/* ---- the VM, its vCPUs, the files ---- */

static void vm_put(struct kvm_vm *vm)
{
    if (--vm->refs > 0)
        return;
    if (vm->root) {
        s2_clear(vm, P2V(vm->root), 1024, 30, 0, 0, ~0UL, 1);
        s2_forget(vm);
        frame_free(vm->root);
        frame_free(vm->root + PAGE_SIZE);
    }
    vmid_used[vm->vmid] = 0;
    for (int i = 0; i < KVM_IOEVENTFDS; i++)
        if (vm->ioev[i].used)
            file_close(vm->ioev[i].ev);
    for (int k = 0; k < 16; k++)
        if (irqfd_vms[k] == vm)
            irqfd_vms[k] = 0;
    for (int i = 0; i < KVM_IRQFDS; i++)
        if (vm->irqfd[i].used) {
            eventfd_hook(vm->irqfd[i].ev, 0, 0);
            file_close(vm->irqfd[i].ev);
        }
    if (vm->route)
        kfree(vm->route);
    vits_free(vm);
    vgic_free(vm);
    if (vm->mm)
        mm_drop(vm->mm);
    kfree(vm);
}

static void vcpu_free(struct kvm_vcpu *v)
{
    if (v->c)
        ctx_put(v->c);
    if (v->runip)
        inode_drop(v->runip);
    kfree(v);
}

/* a descriptor for obj, which is the file's from here on: let go (kvm_close) if there is none */
static long give(int kind, void *obj, uint64_t device)   /* (off: which device's, for the attributes) */
{
    struct file none = { .kind = kind, .priv = obj };
    struct file *f = file_new(kind, O_RDWR);
    if (!f) {
        kvm_close(&none);
        return -ENOMEM;
    }
    f->priv = obj;
    f->off = device;
    int fd = fd_install(f, 0, 1);
    if (fd < 0)
        file_close(f);
    return fd;
}

static int most_vcpus(void) { return kvm_gich ? 8 : KVM_VCPUS; }        /* (a GICv2 knows 8 CPUs) */

static long create_vcpu(struct kvm_vm *vm, uint64_t id)
{
    if (id >= (uint64_t)most_vcpus())
        return -EINVAL;
    id = array_index_nospec(id, KVM_VCPUS);
    if (vm->vcpu[id])
        return -EEXIST;
    if (vm->vgic_ready)
        return -EBUSY;                  /* (its redistributors are laid out) */
    struct kvm_vcpu *v = kzalloc(sizeof *v);
    if (!v)
        return -ENOMEM;
    uint64_t pa = 0;
    v->id = (int)id;
    v->cpu = -1;
    v->c = ctx_new();
    v->runip = fs_anon_file(0600, "kvm-vcpu");
    if (v->runip) {
        inode_hold(v->runip);
        v->runip->size = PAGE_SIZE;
    }
    if (!v->c || !v->runip || fs_page(v->runip, 0, &pa, 1) < 0 || !pa) {
        vcpu_free(v);
        return -ENOMEM;
    }
    v->runip->seals = F_SEAL_SEAL | F_SEAL_GROW | F_SEAL_SHRINK;
    v->run = P2V(pa);
    memset(v->run, 0, PAGE_SIZE);
    struct hyp_ctx *c = v->c;
    uint64_t parange = read_sysreg(id_aa64mmfr0_el1) & 0xF, dfr = read_sysreg(id_aa64dfr0_el1) >> 8 & 0xF;
    c->vtcr = 1UL << 31 | (parange > 5 ? 5 : parange) << 16 | 3 << 12 | 1 << 10 | 1 << 8 | 1 << 6 | (64 - IPA_BITS);
    /* VM, SWIO, PTW; interrupts and SErrors to EL2; TLB and barrier operations for all its CPUs; WFI, the ID
       registers, SMC and the makers' own registers trapped,
       ACTLR, the error records, LORegions; EL1 64-bit */
    c->hcr = 1 | 1 << 1 | 1 << 2 | 7 << 3 | 1 << 9 | 1 << 10 | 1 << 13 | 1UL << 18 | 1UL << 19 | 1UL << 20 | 1UL << 21 | 1UL << 31 |
             1UL << 35 | 1UL << 36;
    c->mdcr = 7 << 9 | 3 << 5 | 1 << 14 | 1 << 19 | (dfr && dfr != 15 ? read_sysreg(pmcr_el0) >> 11 & 31 : 0);     /* debugging, the PMU, profiling and tracing trapped */
    c->nlr = (uint64_t)kvm_nlr;
    c->nap = (uint64_t)kvm_nap;
    v->vm = vm;
    vcpu_reset(v);
    vm->refs++;
    vm->vcpu[id] = v;
    if (vm->nvcpu <= (int)id)
        vm->nvcpu = (int)id + 1;
    return give(FILE_KVM_VCPU, v, 0);
}

static long create_vm(uint64_t type)
{
    if (type & ~0xFFUL || (type && (type < 32 || type > IPA_BITS)))
        return -EINVAL;                 /* (the bits of address wanted; 0: 40) */
    if (why)
        return -EOPNOTSUPP;
    int id = 1;                         /* (0 is the kernel's own) */
    while (id < 256 && vmid_used[id])
        id++;
    if (id == 256)
        return -ENOSPC;
    struct kvm_vm *vm = kzalloc(sizeof *vm);
    if (!vm)
        return -ENOMEM;
    vm->refs = 1;
    vm->vmid = id;
    vmid_used[id] = 1;
    vm->cntvoff = cycles();
    vm->root = frames_alloc_contig(2, 2 * PAGE_SIZE);
    vm->mm = mm_hold(current);
    if (!vm->root || !vm->mm) {
        vm_put(vm);
        return -ENOMEM;
    }
    return give(FILE_KVM_VM, vm, 0);
}

/* ---- ioctls ---- */

#define KIO(nr)        (0xAE00u | (nr))
#define KIOW(nr, sz)   (0x40000000u | ((uint32_t)(sz) << 16) | 0xAE00u | (nr))
#define KIOR(nr, sz)   (0x80000000u | ((uint32_t)(sz) << 16) | 0xAE00u | (nr))
#define KIOWR(nr, sz)  (0xC0000000u | ((uint32_t)(sz) << 16) | 0xAE00u | (nr))

#define KVM_GET_API_VERSION         KIO(0x00)
#define KVM_CREATE_VM               KIO(0x01)
#define KVM_CHECK_EXTENSION         KIO(0x03)
#define KVM_GET_VCPU_MMAP_SIZE      KIO(0x04)
#define KVM_CREATE_VCPU             KIO(0x41)
#define KVM_GET_DIRTY_LOG           KIOW(0x42, 16)
#define KVM_SET_USER_MEMORY_REGION  KIOW(0x46, 32)
#define KVM_IRQ_LINE                KIOW(0x61, 8)
#define KVM_SET_GSI_ROUTING         KIOW(0x6a, 8)
#define KVM_IRQFD                   KIOW(0x76, 32)
#define KVM_IOEVENTFD               KIOW(0x79, 64)
#define KVM_RUN                     KIO(0x80)
#define KVM_GET_MP_STATE            KIOR(0x98, 4)
#define KVM_SET_MP_STATE            KIOW(0x99, 4)
#define KVM_GET_ONE_REG             KIOW(0xab, 16)
#define KVM_SET_ONE_REG             KIOW(0xac, 16)
#define KVM_SIGNAL_MSI              KIOW(0xa5, 32)
#define KVM_ARM_VCPU_INIT           KIOW(0xae, 32)
#define KVM_ARM_PREFERRED_TARGET    KIOR(0xaf, 32)
#define KVM_GET_REG_LIST            KIOWR(0xb0, 8)
#define KVM_CREATE_DEVICE           KIOWR(0xe0, 12)
#define KVM_SET_DEVICE_ATTR         KIOW(0xe1, 24)
#define KVM_GET_DEVICE_ATTR         KIOW(0xe2, 24)
#define KVM_HAS_DEVICE_ATTR         KIOW(0xe3, 24)

#define TARGET_GENERIC_V8 5
#define DEV_VGIC_V2 5
#define DEV_VGIC_V3 7
#define DEV_ITS     8
#define MP_RUNNABLE 0
#define MP_STOPPED  5

static long check_extension(uint64_t cap)
{
    switch (cap) {
    case 0:   /* KVM_CAP_IRQCHIP (made by KVM_CREATE_DEVICE) */
    case 3:   /* USER_MEMORY */
    case 14:  /* MP_STATE */
    case 21:  /* DESTROY_MEMORY_REGION_WORKS */
    case 30:  /* JOIN_MEMORY_REGIONS_WORKS */
    case 32:  /* IRQFD */
    case 36:  /* IOEVENTFD */
    case 40:  /* INTERNAL_ERROR_DATA */
    case 70:  /* ONE_REG */
    case 81:  /* READONLY_MEM */
    case 87:  /* ARM_PSCI */
    case 89:  /* DEVICE_CTRL */
    case 100: /* IOEVENTFD_NO_LENGTH */
    case 102: /* ARM_PSCI_0_2 */
    case 105: /* CHECK_EXTENSION_VM */
    case 122: /* IOEVENTFD_ANY_LENGTH */
    case 136: /* IMMEDIATE_EXIT */
        return 1;
    case 77:  /* SIGNAL_MSI */
    case 131: /* MSI_DEVID */
        return !kvm_gich;               /* (the ITS's: a GICv3's) */
    case 25:  /* IRQ_ROUTING: how many GSIs */
        return KVM_GSIS;
    case 9:   /* NR_VCPUS */
    case 66:  /* MAX_VCPUS */
    case 128: /* MAX_VCPU_ID */
        return most_vcpus();
    case 10:  /* NR_MEMSLOTS */
        return KVM_SLOTS;
    case 165: /* ARM_VM_IPA_SIZE */
        return IPA_BITS;
    }
    return 0;
}

static long sys_ioctl_kvm(uint64_t req, unsigned long arg)
{
    switch (req) {
    case KVM_GET_API_VERSION:
        return 12;
    case KVM_CREATE_VM:
        return create_vm(arg);
    case KVM_CHECK_EXTENSION:
        return why ? 0 : check_extension(arg);
    case KVM_GET_VCPU_MMAP_SIZE:
        return PAGE_SIZE;
    }
    return -EINVAL;
}

static long device_attr(struct kvm_vm *vm, int which, int what, uint64_t arg)
{
    struct { uint32_t flags, group; uint64_t attr, addr; } a;
    if (copy_from_user(&a, arg, sizeof a))
        return -EFAULT;
    if (a.flags)
        return -EINVAL;
    return which == DEV_VGIC_V3 || which == DEV_VGIC_V2 ? vgic_attr(vm, what, a.group, a.attr, a.addr)
         : which == DEV_ITS ? vits_attr(vm, what, a.group, a.attr, a.addr) : -ENXIO;
}

static long dirty_log(struct kvm_vm *vm, uint64_t arg)  /* (every page, always: never wrong, only slow) */
{
    struct { uint32_t slot, pad; uint64_t bitmap; } d;
    if (copy_from_user(&d, arg, sizeof d))
        return -EFAULT;
    if (d.slot >= KVM_SLOTS)
        return -ENOENT;
    struct kvm_slot *s = &vm->slot[array_index_nospec(d.slot, KVM_SLOTS)];
    if (!s->used || !(s->flags & KVM_MEM_LOG_DIRTY_PAGES))
        return -ENOENT;
    uint64_t pages = s->size / PAGE_SIZE, words = (pages + 63) / 64;
    for (uint64_t w = 0; w < words; w++) {
        uint64_t bits = w + 1 < words || !(pages % 64) ? ~0UL : (1UL << (pages % 64)) - 1;
        if (copy_to_user(d.bitmap + 8 * w, &bits, 8))
            return -EFAULT;
    }
    return 0;
}

static long vm_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    struct kvm_vm *vm = f->priv;
    if (current->mm != vm->mm)
        return -EIO;                    /* (a VM is its VMM's: Linux's answer to another) */
    switch (req) {
    case KVM_CREATE_VCPU:
        return create_vcpu(vm, arg);
    case KVM_SET_USER_MEMORY_REGION:
        return set_memory(vm, arg);
    case KVM_CHECK_EXTENSION:
        return check_extension(arg);
    case KVM_GET_DIRTY_LOG:
        return dirty_log(vm, arg);
    case KVM_IOEVENTFD:
        return set_ioeventfd(vm, arg);
    case KVM_IRQFD:
        return set_irqfd(vm, arg);
    case KVM_IRQ_LINE: {                /* what (1 shared, 2 a CPU's own), whose, which; up or down */
        uint32_t l[2];
        if (copy_from_user(l, arg, 8))
            return -EFAULT;
        uint32_t type = l[0] >> 24 & 15, cpu = l[0] >> 16 & 0xFF, irq = l[0] & 0xFFFF;
        if (!vm->vgic_ready)
            return -ENXIO;
        if ((type != 1 && type != 2) || (type == 1 && (irq < 32 || irq >= (uint32_t)vm->nirqs)) ||
            (type == 2 && (irq < 16 || irq > 31 || cpu >= KVM_VCPUS)))
            return -EINVAL;
        vgic_line(vm, type == 2 ? (int)array_index_nospec(cpu, KVM_VCPUS) : 0, (int)array_index_nospec(irq, VIRQS), l[1] != 0);
        return 0;
    }
    case KVM_SET_GSI_ROUTING:
        return vm->vgic ? set_routes(vm, arg) : -ENXIO;
    case KVM_SIGNAL_MSI: {              /* 1: the guest takes it; 0: it has nothing mapped to it */
        struct { uint32_t lo, hi, data, flags, dev; uint8_t pad[12]; } m;
        if (copy_from_user(&m, arg, sizeof m))
            return -EFAULT;
        if (!vm->its)
            return -ENODEV;
        if (m.flags != 1)               /* (KVM_MSI_VALID_DEVID) */
            return -EINVAL;
        return vits_msi(vm, m.dev, m.data) < 0 ? 0 : 1;
    }
    case KVM_ARM_PREFERRED_TARGET: {
        uint32_t t[8] = { TARGET_GENERIC_V8 };
        return copy_to_user(arg, t, sizeof t) ? -EFAULT : 0;
    }
    case KVM_CREATE_DEVICE: {           /* its descriptor: the VM's again, for the attributes */
        uint32_t d[3];
        if (copy_from_user(d, arg, sizeof d))
            return -EFAULT;
        uint32_t gic = kvm_gich ? DEV_VGIC_V2 : DEV_VGIC_V3;
        if (d[0] != gic && (d[0] != DEV_ITS || kvm_gich))
            return -ENODEV;             /* (the machine's own version alone) */
        if (d[2] & 1)                   /* (only asked) */
            return 0;
        if (d[0] == DEV_ITS && !vm->vgic)
            return -ENODEV;             /* (the interrupt controller first) */
        long e = d[0] == DEV_ITS ? vits_create(vm) : vgic_create(vm, kvm_gich ? 2 : 3);
        if (e < 0)
            return e;
        for (int i = 0; d[0] == gic && i < vm->nvcpu; i++)
            if (vm->vcpu[i])
                vgic_vcpu_reset(vm->vcpu[i]);
        vm->refs++;
        long fd = give(FILE_KVM_VM, vm, d[0]);
        d[1] = (uint32_t)fd;
        return fd < 0 ? fd : copy_to_user(arg, d, sizeof d) ? -EFAULT : 0;
    }
    case KVM_SET_DEVICE_ATTR:
        return device_attr(vm, (int)f->off, 0, arg);
    case KVM_GET_DEVICE_ATTR:
        return device_attr(vm, (int)f->off, 1, arg);
    case KVM_HAS_DEVICE_ATTR:
        return device_attr(vm, (int)f->off, 2, arg);
    }
    return -ENOTTY;
}

static long vcpu_ioctl(struct kvm_vcpu *v, uint64_t req, unsigned long arg)
{
    if (current->mm != v->vm->mm)
        return -EIO;
    if (v->owner)                       /* (another thread is in KVM_RUN: Linux's waits for it) */
        return -EBUSY;
    if (req == KVM_ARM_VCPU_INIT) {
        uint32_t t[8];
        if (copy_from_user(t, arg, sizeof t))
            return -EFAULT;
        if (t[0] != TARGET_GENERIC_V8 || (t[1] & ~5u) || t[2] || t[3] || t[4] || t[5] || t[6] || t[7])
            return -EINVAL;             /* (1 starts off, 4 PSCI 0.2) */
        vcpu_reset(v);
        v->inited = 1;
        v->wfi = 0;
        v->off = t[1] & 1;
        return 0;
    }
    if (!v->inited)
        return -ENOEXEC;
    switch (req) {
    case KVM_RUN: {
        if (arg)
            return -EINVAL;
        v->owner = 1;
        long r = vcpu_run(v);
        v->owner = 0;
        return r;
    }
    case KVM_GET_ONE_REG:
        return one_reg(v, arg, 0);
    case KVM_SET_ONE_REG:
        return one_reg(v, arg, 1);
    case KVM_GET_REG_LIST:
        return reg_list(arg);
    case KVM_GET_MP_STATE: {
        uint32_t s = v->off ? MP_STOPPED : MP_RUNNABLE;
        return copy_to_user(arg, &s, 4) ? -EFAULT : 0;
    }
    case KVM_SET_MP_STATE: {
        uint32_t s;
        if (copy_from_user(&s, arg, 4))
            return -EFAULT;
        if (s != MP_STOPPED && s != MP_RUNNABLE)
            return -EINVAL;
        v->off = s == MP_STOPPED;
        return 0;
    }
    case KVM_SET_DEVICE_ATTR: case KVM_GET_DEVICE_ATTR: case KVM_HAS_DEVICE_ATTR:
        return -ENXIO;                  /* (none of a vCPU's own) */
    }
    return -ENOTTY;
}

int kvm_open(struct file **out, int flags)
{
    struct file *f = file_new(FILE_KVM, flags);
    if (!f)
        return -ENOMEM;
    *out = f;
    return 0;
}

long kvm_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    return f->kind == FILE_KVM ? sys_ioctl_kvm(req, arg) : f->kind == FILE_KVM_VM ? vm_ioctl(f, req, arg)
                                                                                  : vcpu_ioctl(f->priv, req, arg);
}

void kvm_close(struct file *f)
{
    if (f->kind == FILE_KVM_VM && f->priv) {
        vm_put(f->priv);
    } else if (f->kind == FILE_KVM_VCPU && f->priv) {
        struct kvm_vcpu *v = f->priv;
        struct kvm_vm *vm = v->vm;
        vm->vcpu[v->id] = 0;
        for (int c = 0; c < MAXCPU; c++)        /* (its number may come again) */
            if (vm->last[c] == v->id + 1)
                vm->last[c] = 0xFF;
        vcpu_free(v);
        vm_put(vm);
    }
    f->priv = 0;
}

struct inode *kvm_vcpu_pages(struct file *f, uint64_t off, uint64_t len)
{
    return f->kind == FILE_KVM_VCPU && f->priv && off == 0 && len <= PAGE_SIZE ? ((struct kvm_vcpu *)f->priv)->runip : 0;
}

void kvm_make_node(void)
{
    probe();
    if (why) {
        kprintf("kvm: no /dev/kvm (%s)\n", why);
        return;
    }
    kprintf("kvm: guests by EL2, %d list registers\n", kvm_nlr);
    fs_mknod(fs_ipath(mount_devroot()), "kvm", S_IFCHR | 0600, DEV_KVM);        /* (root's; udev's rule gives it to group kvm) */
}

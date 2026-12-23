/* Rainyday x86-64: the local APIC of each CPU (its timer, the end of an
   interrupt, messages between CPUs) and the I/O APIC (the ISA and PCI
   interrupt lines, sent to the boot CPU). Used when ACPI describes them;
   the 8259 PICs are then masked and the local APIC timer ticks instead of
   the 8254. */
#include <stdint.h>
#include "apic.h"
#include "asm/io.h"
#include "tsc.h"
#include "../../mm.h"
#include "../../proc.h"
#include "../../kprintf.h"
#include "../../dev/iommu.h"
#include "asm/clock.h"
#include "asm/smp.h"

#define LAPIC_ID       0x020
#define LAPIC_TPR      0x080
#define LAPIC_EOI      0x0B0
#define LAPIC_SVR      0x0F0
#define LAPIC_ESR      0x280
#define LAPIC_ICR_LO   0x300
#define LAPIC_ICR_HI   0x310
#define LAPIC_TIMER    0x320
#define LAPIC_TINIT    0x380
#define LAPIC_TCUR     0x390
#define LAPIC_TDIV     0x3E0
#define TIMER_PERIODIC (1u << 17)
#define LVT_MASKED     (1u << 16)

static volatile uint32_t *lapic;
static volatile uint32_t *ioapic[4];
static int active;
static uint32_t ticks_per_hz;           /* the timer's count for one tick (divider 16) */
static uint32_t boot_apic_id;

static uint32_t lapic_read(uint32_t reg)
{
    return lapic[reg / 4];
}

static void lapic_write(uint32_t reg, uint32_t v)
{
    lapic[reg / 4] = v;
    (void)lapic[LAPIC_ID / 4];          /* (the write lands before what follows) */
}

static uint32_t ioapic_read(int n, uint32_t reg)
{
    ioapic[n][0] = reg;
    return ioapic[n][4];
}

static void ioapic_write(int n, uint32_t reg, uint32_t v)
{
    ioapic[n][0] = reg;
    ioapic[n][4] = v;
}

/* an entry: vector, polarity, trigger, mask in lo; to the local APIC dest;
   through the IOMMU's interrupt remapping when it is on */
static void rte_write(int n, uint32_t pin, uint32_t lo, uint32_t dest)
{
    uint32_t hi = dest << 24;
    iommu_irq_ioapic(acpi.ioapic_id[n], &lo, &hi);
    ioapic_write(n, 0x11 + 2 * pin, hi);
    ioapic_write(n, 0x10 + 2 * pin, lo);
}

static uint32_t ioapic_pins(int n)
{
    return ((ioapic_read(n, 1) >> 16) & 0xFF) + 1;
}

/* the I/O APIC and pin that GSI gsi arrives on: 0, or -1 for none */
static int gsi_pin(uint32_t gsi, int *n, uint32_t *pin)
{
    for (int i = 0; i < acpi.nioapic; i++)
        if (gsi >= acpi.ioapic_gsi[i] && gsi - acpi.ioapic_gsi[i] < ioapic_pins(i)) {
            *n = i;
            *pin = gsi - acpi.ioapic_gsi[i];
            return 0;
        }
    return -1;
}

int apic_active(void)
{
    return active;
}

uint32_t apic_id(void)
{
    return active ? lapic_read(LAPIC_ID) >> 24 : 0;
}

void apic_eoi(void)
{
    lapic_write(LAPIC_EOI, 0);
}

static void spin_ns(uint64_t ns)
{
    uint64_t end = clock_ns() + ns;
    while (clock_ns() < end)
        __asm__ volatile ("pause");
}

/* Fine timeouts (0087): the timer stays periodic, but after each of its
   interrupts its count is set to reach the next tick's boundary or the
   earliest fine deadline (proc.c's hr_next), whichever comes first; a
   deadline set sooner than this CPU's timer is armed for sets it again
   at once. Writing the count restarts the timer and makes it the period,
   so one not armed again still interrupts (at the last count) and the
   ticks, which follow the clock, still come. Only with a fine clock: on
   the tick-counting one each interrupt is a tick. */
#define MIN_ARM_NS 4000                 /* (sooner: no faster than an interrupt's own cost) */
static uint64_t armed_at[MAXCPU];       /* each CPU's next interrupt, clock_ns */

static void arm(uint64_t want)
{
    uint64_t now = clock_ns(), tick = 1000000000ULL / HZ;
    uint64_t at = (now / tick + 1) * tick;
    if (want < at)
        at = want;
    if (at < now + MIN_ARM_NS)
        at = now + MIN_ARM_NS;
    uint64_t count = (at - now) * ticks_per_hz / tick;
    if (count < 1)
        count = 1;
    if (count > ticks_per_hz)
        count = ticks_per_hz;
    armed_at[cpu_index()] = at;
    lapic_write(LAPIC_TINIT, (uint32_t)count);
}

void arch_timer_rearm(void)
{
    if (active && clock_fine())
        arm(hr_next());
}

void arch_timer_soon(uint64_t ns)
{
    if (active && clock_fine() && ns < armed_at[cpu_index()])
        arm(ns);
}

/* this CPU's local APIC on, its timer ticking at HZ */
static void local_on(void)
{
    lapic_write(LAPIC_TPR, 0);
    lapic_write(LAPIC_SVR, 0x100 | VEC_SPURIOUS);
    lapic_write(LAPIC_ESR, 0);
    lapic_write(LAPIC_ESR, 0);
    lapic_write(LAPIC_TDIV, 0x3);       /* divide by 16 */
    lapic_write(LAPIC_TIMER, VEC_IRQ0 | TIMER_PERIODIC);
    lapic_write(LAPIC_TINIT, ticks_per_hz);
}

/* the timer's count in 10 ms, against the cycle counter */
static uint32_t measure(void)
{
    lapic_write(LAPIC_TDIV, 0x3);
    lapic_write(LAPIC_TIMER, LVT_MASKED);
    lapic_write(LAPIC_TINIT, 0xFFFFFFFF);
    uint64_t t0 = clock_ns();
    while (clock_ns() < t0 + 10000000)
        __asm__ volatile ("pause");
    uint32_t done = 0xFFFFFFFF - lapic_read(LAPIC_TCUR);
    uint64_t t1 = clock_ns();
    lapic_write(LAPIC_TINIT, 0);
    return (uint32_t)((uint64_t)done * 10000000 / (t1 - t0));
}

/* the median of three (a virtual CPU may be held up during one) */
static void calibrate(void)
{
    uint32_t m[3];
    for (int i = 0; i < 3; i++)
        m[i] = measure();
    uint32_t lo = m[0] < m[1] ? m[0] : m[1], hi = m[0] < m[1] ? m[1] : m[0];
    uint32_t med = m[2] < lo ? lo : m[2] > hi ? hi : m[2];
    ticks_per_hz = (uint32_t)((uint64_t)med * 100 / HZ);
    if (ticks_per_hz < 1000)
        ticks_per_hz = 1000;
}

int apic_init(void)
{
    if (acpi_init() < 0 || !acpi.nioapic)
        return -1;
    lapic = ioremap(acpi.lapic_phys, PAGE_SIZE);        /* (x86-64: in the direct map) */
    for (int n = 0; n < acpi.nioapic; n++)
        ioapic[n] = ioremap(acpi.ioapic_phys[n], PAGE_SIZE);
    /* the PICs: every line masked (they stay programmed at 32..47, so a
       stray one is still a known vector) */
    outb(0x21, 0xFF);
    outb(0xA1, 0xFF);
    /* every I/O APIC input masked until a driver asks for it */
    for (int n = 0; n < acpi.nioapic; n++)
        for (uint32_t i = 0; i < ioapic_pins(n); i++) {
            ioapic_write(n, 0x10 + 2 * i, LVT_MASKED);
            ioapic_write(n, 0x11 + 2 * i, 0);
        }
    boot_apic_id = lapic_read(LAPIC_ID) >> 24;
    calibrate();
    local_on();
    active = 1;
    kprintf("rainyday: APIC: %d CPU%s, I/O APIC at %#llx, timer %u per tick\n", acpi.ncpu,
            acpi.ncpu == 1 ? "" : "s", acpi.ioapic_phys[0], ticks_per_hz);
    return 0;
}

void apic_ap_init(void)
{
    local_on();
}

/* S3: the I/O APICs' entries kept (the reset masks them all), the PICs
   and the local APIC set up again as at boot */
#define MAXPINS 120
static uint32_t saved_rte[4][MAXPINS][2];

void apic_suspend(void)
{
    for (int n = 0; active && n < acpi.nioapic; n++)
        for (uint32_t i = 0; i < ioapic_pins(n) && i < MAXPINS; i++) {
            saved_rte[n][i][0] = ioapic_read(n, 0x10 + 2 * i);
            saved_rte[n][i][1] = ioapic_read(n, 0x11 + 2 * i);
        }
}

void apic_resume(void)
{
    if (!active)
        return;
    outb(0x21, 0xFF);
    outb(0xA1, 0xFF);
    local_on();
    for (int n = 0; n < acpi.nioapic; n++)
        for (uint32_t i = 0; i < ioapic_pins(n) && i < MAXPINS; i++) {
            ioapic_write(n, 0x10 + 2 * i, LVT_MASKED);
            ioapic_write(n, 0x11 + 2 * i, saved_rte[n][i][1]);
            ioapic_write(n, 0x10 + 2 * i, saved_rte[n][i][0]);
        }
}

/* line irq (an ISA number; PCI lines are given as such too) to the boot
   CPU, at vector 32 + irq, as the MADT's override says it signals */
void apic_unmask(int irq)
{
    if (!active || irq < 0 || irq >= 16 || irq == 0)
        return;                         /* (0: the 8254; the local timer ticks instead) */
    int n;
    uint32_t pin;
    if (gsi_pin(acpi.gsi[irq], &n, &pin) < 0)
        return;
    uint16_t f = acpi.flags[irq];
    /* no override in the MADT: the chipset's edge/level control registers
       (ELCR, 0x4D0/0x4D1) say which lines the firmware gave to PCI, and
       those are level-triggered and active low (PCI's INTx) */
    if (!f && acpi.gsi[irq] == (uint32_t)irq && (inb((uint16_t)(0x4D0 + irq / 8)) >> (irq % 8)) & 1)
        f = 3 | 3 << 2;
    uint32_t lo = (uint32_t)(VEC_IRQ0 + irq);
    if ((f & 3) == 3)
        lo |= 1u << 13;                 /* active low */
    if (((f >> 2) & 3) == 3)
        lo |= 1u << 15;                 /* level triggered */
    rte_write(n, pin, lo, boot_apic_id);
}

/* a GSI to a vector of its own (from msi_alloc) on the boot CPU:
   edge-triggered and active high (a microVM's virtio-mmio devices, whose
   lines need not be ISA ones), or level-triggered and active low (PCI's
   INTx). -1: no such pin. */
int apic_route_gsi(uint32_t gsi, int vec, int pci)
{
    int n;
    uint32_t pin;
    if (!active || gsi_pin(gsi, &n, &pin) < 0)
        return -1;
    rte_write(n, pin, (uint32_t)vec | (pci ? 1u << 13 | 1u << 15 : 0), boot_apic_id);
    return 0;
}

/* interrupt remapping just came on: the entries already set go through it */
void apic_remap_ioapics(void)
{
    if (!active)
        return;
    for (int n = 0; n < acpi.nioapic; n++)
        for (uint32_t i = 0; i < ioapic_pins(n); i++) {
            uint32_t lo = ioapic_read(n, 0x10 + 2 * i), hi = ioapic_read(n, 0x11 + 2 * i);
            if ((hi >> 16) & 1 || (lo & 0xFF) < 16)
                continue;               /* already remapped, or never set */
            rte_write(n, i, lo, hi >> 24);
        }
}

static void icr(uint32_t dest, uint32_t lo)
{
    lapic_write(LAPIC_ICR_HI, dest << 24);
    lapic_write(LAPIC_ICR_LO, lo);
    for (int i = 0; i < 1000000 && (lapic_read(LAPIC_ICR_LO) & (1u << 12)); i++)
        __asm__ volatile ("pause");
}

void apic_send_ipi(uint32_t dest, int vector)
{
    if (active)
        icr(dest, (uint32_t)vector);
}

void apic_send_ipi_others(int vector)
{
    if (active)
        icr(0, (uint32_t)vector | (3u << 18));      /* all excluding self */
}

void apic_send_nmi_others(void)
{
    if (active)
        icr(0, 4u << 8 | 3u << 18);     /* delivery mode NMI, all excluding self */
}

/* INIT, then two STARTUPs at the trampoline's page */
int apic_start_cpu(uint32_t dest, uint32_t trampoline_phys)
{
    if (!active || (trampoline_phys & 0xFFF) || trampoline_phys >= 0x100000)
        return -1;
    icr(dest, 0x4500);                  /* INIT, level assert */
    spin_ns(10000000);
    for (int i = 0; i < 2; i++) {
        icr(dest, 0x4600 | (trampoline_phys >> 12));
        spin_ns(200000);
    }
    return 0;
}

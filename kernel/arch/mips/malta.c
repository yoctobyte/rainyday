/* Rainyday mips: the Malta board: its north bridge (a Galileo GT-64120: PCI),
   the PIIX4 south bridge's PC parts (two i8259 interrupt controllers, the
   i8254 timer to measure the CPU's counter with, the CMOS clock, power), and
   the board's reset register. An interrupt's number here is its i8259 line. */
#include <stdint.h>
#include "asm/clock.h"
#include "asm/io.h"
#include "asm/irq.h"
#include "asm/rtc.h"
#include "asm/smp.h"
#include "../../kprintf.h"
#include "../../mm.h"
#include "../../random.h"
#include "../../lib/fdt.h"
#include "../common/common.h"
#include "mips.h"

#define REG(pa) ((volatile uint8_t *)(KSEG1 + (pa)))    /* (KSEG1: no mapping needed, so before there are any) */
#define ISA(port) REG(0x18000000u + (port))
#define PIIX4 10                        /* its slot; function 3: power management */

/* ---- the interrupt controllers ---- */

#define NIRQ  16
#define NLINE 32
static struct line { int irq; void (*fn)(void); void (*fn_arg)(void *); void *arg; } lines[NLINE];
static uint32_t counts[NIRQ], own[MAXCPU][2];   /* (the board's: the first CPU has them); each CPU's timer, messages */
static uint16_t masked = 0xFFFB;        /* (line 2: the second controller) */

int irq_spec(const uint32_t *c, int n, int *level)
{
    *level = 1;
    return n == 1 && c[0] < NIRQ ? (int)c[0] : -1;
}

static void masks_out(void)
{
    writeb((uint8_t)masked, ISA(0x21));
    writeb((uint8_t)(masked >> 8), ISA(0xA1));
}

int malta_irq_init(void)
{
    if (fdt_find(0, "intel,i8259") < 0)
        return -1;
    static const uint8_t first[4] = { 0x11, 0x20, 4, 1 }, second[4] = { 0x11, 0x28, 2, 1 };
    writeb(first[0], ISA(0x20));
    writeb(second[0], ISA(0xA0));
    for (int i = 1; i < 4; i++) {
        writeb(first[i], ISA(0x21));
        writeb(second[i], ISA(0xA1));
    }
    masks_out();
    writeb(0x0C, ISA(0x4D1));           /* lines 10 and 11, PCI's: levels */
    write_c0(read_c0(12, 0) | ST_IM_PIC, 12, 0);
    return 0;
}

void malta_irq_off(void)                /* (until malta_irq_init) */
{
    writeb(0xFF, ISA(0x21));
    writeb(0xFF, ISA(0xA1));
}

void irq_unmask(int irq)
{
    if (irq > 0 && irq < NIRQ)
        masked &= (uint16_t)~(1u << irq);
    masks_out();
}

void irq_mask(int irq)
{
    if (irq > 0 && irq < NIRQ && irq != 2)
        masked |= (uint16_t)(1u << irq);
    masks_out();
}

void irq_edge(int irq) { (void)irq; }

static int add(int irq, void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    for (int i = 0; irq > 0 && irq < NIRQ && irq != 2 && i < NLINE; i++)
        if (!lines[i].irq) {
            lines[i] = (struct line){ irq, fn, fn_arg, arg };
            irq_unmask(irq);
            return 0;
        }
    return -1;
}

static void drop(int irq, void (*fn_arg)(void *), void *arg)
{
    int left = 0;
    for (int i = 0; i < NLINE; i++) {
        if (lines[i].irq == irq && lines[i].fn_arg == fn_arg && lines[i].arg == arg)
            lines[i] = (struct line){ 0, 0, 0, 0 };
        left += lines[i].irq == irq;
    }
    if (!left)
        irq_mask(irq);
}

void irq_register(int irq, void (*fn)(void))
{
    if (add(irq, fn, 0, 0) < 0)
        kprintf("rainyday: interrupt %d: no handler possible\n", irq);
}

int irq_register_arg(int irq, void (*fn)(void *), void *arg) { return add(irq, 0, fn, arg); }
void irq_unregister_arg(int irq, void (*fn)(void *), void *arg) { drop(irq, fn, arg); }
int irq_register_gsi(uint32_t gsi, void (*fn)(void), int pci) { (void)pci; return add((int)gsi, fn, 0, 0); }
int irq_register_pci(uint32_t gsi, void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    return add((int)gsi, fn_arg ? 0 : fn, fn_arg, arg);
}
void irq_unregister_pci(uint32_t gsi, void (*fn_arg)(void *), void *arg) { drop((int)gsi, fn_arg, arg); }

/* (no messages) */
int msi_alloc(void (*fn)(void)) { (void)fn; return -1; }
int msi_alloc_arg(void (*fn)(void *), void *arg) { (void)fn; (void)arg; return -1; }
void msi_free(int vec) { (void)vec; }
int msi_message(uint32_t dev, int irq, uint64_t *address, uint32_t *data)
{
    (void)dev; (void)irq; (void)address; (void)data;
    return -1;
}

static int poll(uint32_t port)          /* the line it would interrupt with, taken; -1: none */
{
    writeb(0x0C, ISA(port));
    uint8_t v = readb(ISA(port));
    return v & 0x80 ? v & 7 : -1;
}

void irq_handle(uint32_t pending, int user)
{
    if (pending & ST_IM_TIMER) {
        own[cpu_index()][0]++;
        timer_irq(user);
    }
    if (pending & ST_IM_IPI)
        own[cpu_index()][1]++;
    if (!(pending & ST_IM_PIC))
        return;
    int irq = poll(0x20), any = 0;
    if (irq < 0)
        return;
    if (irq == 2) {
        irq = poll(0xA0);
        writeb(0x62, ISA(0x20));        /* (its line on the first: done) */
        if (irq < 0)
            return;
        writeb((uint8_t)(0x60 | irq), ISA(0xA0));
        irq += 8;
    } else {
        writeb((uint8_t)(0x60 | irq), ISA(0x20));
    }
    counts[irq]++;
    random_add_interrupt(irq);
    for (int i = 0; i < NLINE; i++) {
        struct line l = lines[i];
        if (l.irq != irq)
            continue;
        any = 1;
        if (l.fn)
            l.fn();
        else if (l.fn_arg)
            l.fn_arg(l.arg);
    }
    if (!any)
        irq_mask(irq);                  /* (it would come again for ever) */
}

uint64_t irq_total(void)
{
    uint64_t t = 0;
    for (int i = 0; i < NIRQ; i++)
        t += counts[i];
    for (int c = 0; c < MAXCPU; c++)
        t += own[c][0] + own[c][1];
    return t;
}

long arch_interrupts(char *buf, size_t n)
{
    long len = ksnprintf(buf, n, "    ");
#define ADD(...) (len < (long)n ? (void)(len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__)) : (void)0)
    for (int c = 0; c < MAXCPU; c++)
        if (cpus[c].online)
            ADD("       CPU%d", c);
    ADD("\n");
    for (int i = 0; i < NIRQ; i++) {
        if (!counts[i])
            continue;
        ADD("%3d:", i);
        for (int c = 0; c < MAXCPU; c++)
            if (cpus[c].online)
                ADD(" %10u", c ? 0 : counts[i]);
        ADD("  XT-PIC  device\n");
    }
    for (int k = 0; k < 2; k++) {
        if (k && ncpu < 2)
            continue;
        ADD(k ? "IPI:" : "TIM:");
        for (int c = 0; c < MAXCPU; c++)
            if (cpus[c].online)
                ADD(" %10u", own[c][k]);
        ADD(k ? "  MIPS  messages between CPUs\n" : "  MIPS  timer\n");
    }
#undef ADD
    return len < (long)n ? len : (long)n;
}

/* ---- the CPU's counter against the i8254, which counts 1193182 a second ---- */

static uint32_t pit(void)
{
    writeb(0, ISA(0x43));               /* (hold channel 0's count to be read) */
    uint32_t v = readb(ISA(0x40));
    return v | (uint32_t)readb(ISA(0x40)) << 8;
}

uint32_t malta_count_hz(void)
{
    writeb(0x34, ISA(0x43));            /* channel 0: down from 65536, again and again */
    writeb(0, ISA(0x40));
    writeb(0, ISA(0x40));
    for (int i = 0; i < 1000 && pit() == 0; i++)
        ;
    uint32_t p0 = pit(), c0 = read_c0(9, 0), gone = 0, c1 = c0;
    while (gone < 23864 && c1 - c0 < 400000000u) {      /* 20 ms; or it stands still */
        gone = (p0 - pit()) & 0xFFFF;
        c1 = read_c0(9, 0);
    }
    if (!gone)
        return 0;
    uint64_t hz = (uint64_t)(c1 - c0) * 1193182 / gone;
    return (uint32_t)((hz + 5000) / 10000 * 10000);
}

/* ---- the CMOS clock ---- */

static uint8_t cmos(uint8_t i)
{
    writeb(i, ISA(0x70));
    return readb(ISA(0x71));
}

static void cmos_out(uint8_t i, uint8_t v)
{
    writeb(i, ISA(0x70));
    writeb(v, ISA(0x71));
}

static const uint8_t place[6] = { 9, 8, 7, 4, 2, 0 };   /* year .. second */

int64_t rtc_fw_get(void)
{
    int t[6], u[6];
    if (fdt_find(0, "intel,i8259") < 0)
        return 0;
    for (int tries = 0; tries < 10; tries++) {
        int same = 1;
        for (int i = 0; i < 1000000 && (cmos(10) & 0x80); i++)
            ;                           /* (it is being counted up) */
        for (int i = 0; i < 6; i++)
            t[i] = cmos(place[i]);
        for (int i = 0; i < 6; i++)
            u[i] = cmos(place[i]), same &= u[i] == t[i];
        if (same)
            break;
    }
    if (!(cmos(11) & 4))                /* two decimal digits a byte */
        for (int i = 0; i < 6; i++)
            t[i] = (t[i] >> 4) * 10 + (t[i] & 15);
    if (t[1] < 1 || t[1] > 12 || t[2] < 1)
        return 0;
    return days_from_civil_k(2000 + t[0] % 100, (unsigned)t[1], (unsigned)t[2]) * 86400 + t[3] * 3600 + t[4] * 60 + t[5];
}

void rtc_fw_set(const int t[6])
{
    uint8_t b = cmos(11);
    cmos_out(11, b | 0x80);             /* (it stands still meanwhile) */
    for (int i = 0; i < 6; i++) {
        int v = i ? t[i] : t[i] % 100;
        cmos_out(place[i], (uint8_t)(b & 4 ? v : v / 10 << 4 | v % 10));
    }
    cmos_out(11, b & 0x7F);
}

/* ---- PCI: the bridge's address and data registers. Its registers are
   little-endian; the data register gives a number in the CPU's order with
   its byte swapping off (pci_host), but for its own slot's, 0 ---- */

#define GT_PCI0_CMD REG(0x1BE00C00u)
#define GT_CFG_ADDR REG(0x1BE00CF8u)
#define GT_CFG_DATA REG(0x1BE00CFCu)

static void config_at(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off)
{
    writel(1u << 31 | (uint32_t)bus << 16 | (uint32_t)dev << 11 | (uint32_t)fn << 8 | (off & 0xFC), GT_CFG_ADDR);
}

uint32_t pci_host_read(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off)
{
    if (off > 0xFF)
        return 0xFFFFFFFFu;             /* (no extended space on such a bus) */
    config_at(bus, dev, fn, off);
    uint32_t v = readl(GT_CFG_DATA);
    return bus || dev ? swap32(v) : v;
}

void pci_host_write(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off, uint32_t v)
{
    if (off > 0xFF)
        return;
    config_at(bus, dev, fn, off);
    writel(bus || dev ? swap32(v) : v, GT_CFG_DATA);
}

int pci_host(int *bus_max)
{
    int node = fdt_find(0, "galileo,gt64120");
    if (node < 0)
        return -1;
    writel(0, GT_PCI0_CMD);
    pci_host_write(0, PIIX4, 0, 0x60, 0x0B0B0A0A);      /* its lines A to D: 10, 10, 11, 11 (malta_dtb.S) */
    *bus_max = 255;
    return node;
}

/* ---- off, and again ---- */

void malta_off(void)
{
    pci_host_write(0, PIIX4, 3, 0x40, 0xFF80);          /* where its power registers are: ports no BAR has */
    pci_host_write(0, PIIX4, 3, 0x80, pci_host_read(0, PIIX4, 3, 0x80) | 1);
    pci_host_write(0, PIIX4, 3, 4, pci_host_read(0, PIIX4, 3, 4) | 1);
    writew(1 << 13, ISA(0xFF84));       /* sleep now, type 0: off */
    for (volatile int i = 0; i < 10000000; i++)
        ;
}

void malta_reset(void)
{
    writel(0x42, REG(0x1F000500));      /* SOFTRES */
    for (volatile int i = 0; i < 10000000; i++)
        ;
}

/* Rainyday x86-64: legacy PICs, the PIT timer and the CMOS real-time clock. */
#include <stdint.h>
#include "../../random.h"
#include "asm/io.h"
#include "irq.h"
#include "apic.h"
#include "tsc.h"
#include "../../console.h"
#include "../../proc.h"
#include "../../panic.h"
#include "../../dev/iommu.h"
#include "../../kprintf.h"
#include "asm/smp.h"

#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1
#define PIC_EOI   0x20

#define PIT_CH0   0x40
#define PIT_CMD   0x43
#define PIT_HZ    1193182

#define IRQ_TIMER  0
#define IRQ_CASCADE 2
#define IRQ_COM1   4

static void pic_init(void)
{
    /* ICW1..ICW4: edge triggered, cascade, vectors 32 and 40, 8086 mode */
    outb(PIC1_CMD, 0x11);
    outb(PIC2_CMD, 0x11);
    outb(PIC1_DATA, 32);
    outb(PIC2_DATA, 40);
    outb(PIC1_DATA, 1 << IRQ_CASCADE);
    outb(PIC2_DATA, 2);
    outb(PIC1_DATA, 0x01);
    outb(PIC2_DATA, 0x01);
}

/* after S3: the PICs programmed again (the APICs: apic_resume masks them) */
void pic_resume(void)
{
    pic_init();
}

void irq_init(void)
{
    pic_init();
    if (apic_init() == 0) {             /* the APICs: the PICs stay masked */
        console_irq_enable();
        apic_unmask(IRQ_COM1);
        return;
    }
    /* unmask the timer, the cascade and COM1 */
    outb(PIC1_DATA, (uint8_t)~((1 << IRQ_TIMER) | (1 << IRQ_CASCADE) | (1 << IRQ_COM1)));
    outb(PIC2_DATA, 0xFF);

    /* channel 0, lobyte/hibyte, mode 3 (square wave) */
    uint16_t div = PIT_HZ / HZ;
    outb(PIT_CMD, 0x36);
    outb(PIT_CH0, div & 0xFF);
    outb(PIT_CH0, div >> 8);

    console_irq_enable();
}

/* PCI interrupt lines are shared: every handler on a line runs, and each
   asks its own device whether it was the one */
#define PER_IRQ 4
static void (*handlers[16][PER_IRQ])(void);
static void (*handlers_arg[16][PER_IRQ])(void *);      /* (and these, with their argument) */
static void *handler_arg[16][PER_IRQ];

/* a handler with an argument on a legacy line (a gated device's INTx);
   irq_unregister_arg takes it off again */
int irq_register_arg(int irq, void (*fn)(void *), void *arg)
{
    if (irq < 0 || irq >= 16)
        return -1;
    for (int i = 0; i < PER_IRQ; i++)
        if (!handlers_arg[irq][i]) {
            handler_arg[irq][i] = arg;
            handlers_arg[irq][i] = fn;
            irq_unmask(irq);
            return 0;
        }
    return -1;
}

void irq_unregister_arg(int irq, void (*fn)(void *), void *arg)
{
    if (irq < 0 || irq >= 16)
        return;
    for (int i = 0; i < PER_IRQ; i++)
        if (handlers_arg[irq][i] == fn && handler_arg[irq][i] == arg) {
            handlers_arg[irq][i] = 0;
            handler_arg[irq][i] = 0;
        }
}

void irq_unmask(int irq)
{
    if (apic_active()) {
        apic_unmask(irq);
    } else if (irq < 8) {
        outb(PIC1_DATA, inb(PIC1_DATA) & (uint8_t)~(1 << irq));
    } else {
        outb(PIC2_DATA, inb(PIC2_DATA) & (uint8_t)~(1 << (irq - 8)));
        outb(PIC1_DATA, inb(PIC1_DATA) & (uint8_t)~(1 << IRQ_CASCADE));
    }
}

void irq_register(int irq, void (*fn)(void))
{
    if (irq < 0 || irq >= 16)
        return;
    for (int i = 0; i < PER_IRQ; i++)
        if (!handlers[irq][i] || handlers[irq][i] == fn) {
            handlers[irq][i] = fn;
            irq_unmask(irq);
            return;
        }
    panic("irq_register: too many handlers on one line");
}

/* a GSI with a vector of its own (see apic_route_gsi); 0: done */
int irq_register_gsi(uint32_t gsi, void (*fn)(void), int pci)
{
    int vec = msi_alloc(fn);
    return vec < 0 ? -1 : apic_route_gsi(gsi, vec, pci);
}

/* ---- PCI interrupt lines by GSI (ACPI's routing): above the ISA lines,
   one vector per GSI, level-triggered and active low, shared ---- */

#define NGSI_LINES 24
static struct gsi_line {
    uint32_t gsi;
    int vec;                            /* 0: a free entry */
    void (*fn[PER_IRQ])(void);
    void (*fn_arg[PER_IRQ])(void *);
    void *arg[PER_IRQ];
} gsi_lines[NGSI_LINES];

static void gsi_dispatch(void *p)
{
    struct gsi_line *l = p;
    for (int i = 0; i < PER_IRQ; i++) {
        if (l->fn[i])
            l->fn[i]();
        if (l->fn_arg[i])
            l->fn_arg[i](l->arg[i]);
    }
}

int irq_register_pci(uint32_t gsi, void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    if (gsi < 16) {
        if (fn_arg)
            return irq_register_arg((int)gsi, fn_arg, arg);
        irq_register((int)gsi, fn);
        return 0;
    }
    struct gsi_line *l = 0;
    for (int i = 0; i < NGSI_LINES && !l; i++)
        if (gsi_lines[i].vec && gsi_lines[i].gsi == gsi)
            l = &gsi_lines[i];
    for (int i = 0; i < NGSI_LINES && !l; i++)
        if (!gsi_lines[i].vec) {
            int vec = msi_alloc_arg(gsi_dispatch, &gsi_lines[i]);
            if (vec < 0)
                return -1;
            l = &gsi_lines[i];
            l->gsi = gsi;
            l->vec = vec;
            if (apic_route_gsi(gsi, vec, 1) < 0) {
                msi_free(vec);
                l->vec = 0;
                return -1;
            }
        }
    if (!l)
        return -1;
    for (int i = 0; i < PER_IRQ; i++)
        if (!l->fn[i] && !l->fn_arg[i]) {
            l->fn[i] = fn;
            l->fn_arg[i] = fn_arg;
            l->arg[i] = arg;
            return 0;
        }
    return -1;
}

void irq_unregister_pci(uint32_t gsi, void (*fn_arg)(void *), void *arg)
{
    if (gsi < 16) {
        irq_unregister_arg((int)gsi, fn_arg, arg);
        return;
    }
    for (int i = 0; i < NGSI_LINES; i++)
        if (gsi_lines[i].vec && gsi_lines[i].gsi == gsi)
            for (int k = 0; k < PER_IRQ; k++)
                if (gsi_lines[i].fn_arg[k] == fn_arg && gsi_lines[i].arg[k] == arg) {
                    gsi_lines[i].fn_arg[k] = 0;
                    gsi_lines[i].arg[k] = 0;
                }
}

/* ---- message-signalled interrupts: a vector per device ---- */

static void (*msi_fn[NMSI])(void);
static void (*msi_fn_arg[NMSI])(void *);
static void *msi_arg[NMSI];

static int msi_slot(void)
{
    if (!apic_active())
        return -1;
    for (int n = 0; n < NMSI; n++)
        if (!msi_fn[n] && !msi_fn_arg[n])
            return n;
    return -1;
}

int msi_alloc(void (*fn)(void))
{
    int n = msi_slot();
    if (n < 0)
        return -1;
    msi_fn[n] = fn;
    return VEC_MSI0 + n;
}

/* a vector whose handler gets arg (one per device interrupt a driver
   process asked for); msi_free gives it back */
int msi_alloc_arg(void (*fn)(void *), void *arg)
{
    int n = msi_slot();
    if (n < 0)
        return -1;
    msi_arg[n] = arg;
    msi_fn_arg[n] = fn;
    return VEC_MSI0 + n;
}

void msi_free(int vec)
{
    int n = vec - VEC_MSI0;
    if (n >= 0 && n < NMSI) {
        msi_fn[n] = 0;
        msi_fn_arg[n] = 0;
        msi_arg[n] = 0;
        iommu_irq_free(vec);
    }
}

/* ---- counts, by CPU: /proc/interrupts and /proc/stat's intr ---- */

static uint32_t counts[MAXCPU][16 + NMSI];     /* the ISA lines, then the vectors from VEC_MSI0 */

static void count(int slot)
{
    counts[cpu_index()][slot]++;
}

static uint64_t slot_total(int slot)
{
    uint64_t t = 0;
    for (int c = 0; c < MAXCPU; c++)
        t += counts[c][slot];
    return t;
}

uint64_t irq_total(void)
{
    uint64_t t = 0;
    for (int s = 0; s < 16 + NMSI; s++)
        t += slot_total(s);
    return t;
}

#define APPEND(...) do { \
        if (len < (long)n) \
            len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__); \
    } while (0)

/* Linux's layout: a column per online CPU, then the controller and a name;
   only lines with a handler, or that have fired */
long arch_interrupts(char *buf, size_t n)
{
    long len = 0;
    APPEND("    ");
    for (int c = 0; c < MAXCPU; c++)
        if (cpus[c].online)
            APPEND("       CPU%-2d", c);
    APPEND("\n");
    for (int s = 0; s < 16 + NMSI; s++) {
        const char *chip, *name = "";
        char what[24];
        if (s < 16) {
            int used = s == IRQ_TIMER || s == IRQ_COM1 || handlers[s][0];
            for (int i = 0; i < PER_IRQ; i++)
                used |= handlers_arg[s][i] != 0;
            if (!used && !slot_total(s))
                continue;
            chip = apic_active() ? "IO-APIC" : "XT-PIC";
            ksnprintf(what, sizeof what, "%d-edge", s);
            name = s == IRQ_TIMER ? "timer" : s == IRQ_COM1 ? "serial" : s == 1 || s == 12 ? "i8042"
                 : s == acpi.sci_irq && acpi.sci_irq ? "acpi" : "";
        } else {
            int m = s - 16;
            if (!msi_fn[m] && !msi_fn_arg[m] && !slot_total(s))
                continue;
            struct gsi_line *l = 0;
            for (int i = 0; i < NGSI_LINES && !l; i++)
                if (gsi_lines[i].vec == VEC_MSI0 + m)
                    l = &gsi_lines[i];
            if (l) {
                chip = "IO-APIC";
                ksnprintf(what, sizeof what, "%u-fasteoi", l->gsi);
            } else {
                chip = "PCI-MSI";
                ksnprintf(what, sizeof what, "vector %d", VEC_MSI0 + m);
            }
        }
        APPEND("%3d:", s < 16 ? s : VEC_MSI0 + s - 16);
        for (int c = 0; c < MAXCPU; c++)
            if (cpus[c].online)
                APPEND(" %10u", counts[c][s]);
        APPEND("  %-8s %-14s %s\n", chip, what, name);
    }
    return len;
}

void msi_handle(int n)
{
    count(16 + n);
    random_add_interrupt(16 + n);
    if (msi_fn[n])
        msi_fn[n]();
    else if (msi_fn_arg[n])
        msi_fn_arg[n](msi_arg[n]);
    apic_eoi();
}

static int spurious(int irq)
{
    /* IRQ 7 / 15 without the in-service bit set: no EOI (for 15, the
       master still saw its cascade line) */
    uint16_t cmd = irq == 7 ? PIC1_CMD : PIC2_CMD;
    outb(cmd, 0x0B);
    if (inb(cmd) & 0x80)
        return 0;
    if (irq == 15)
        outb(PIC1_CMD, PIC_EOI);
    return 1;
}

void irq_handle(int irq, int from_user)
{
    count(irq);
    random_add_interrupt(irq);
    if (!apic_active() && (irq == 7 || irq == 15) && spurious(irq))
        return;
    switch (irq) {
    case IRQ_TIMER:
        timer_tick(from_user);
        arch_timer_rearm();             /* (the next tick, or a fine deadline before it) */
        break;
    case IRQ_COM1:
        console_irq();
        break;
    default:
        for (int i = 0; i < PER_IRQ && handlers[irq][i]; i++)
            handlers[irq][i]();
        for (int i = 0; i < PER_IRQ; i++)
            if (handlers_arg[irq][i])
                handlers_arg[irq][i](handler_arg[irq][i]);
        break;
    }
    if (apic_active()) {
        apic_eoi();
        return;
    }
    if (irq >= 8)
        outb(PIC2_CMD, PIC_EOI);
    outb(PIC1_CMD, PIC_EOI);
}

/* ---- the CMOS clock ---- */

static uint8_t cmos(uint8_t reg)
{
    outb(0x70, reg);
    return inb(0x71);
}

static int from_bcd(int v, int bcd)
{
    return bcd ? (v & 15) + (v >> 4) * 10 : v;
}

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    /* Howard Hinnant's algorithm */
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

/* is there a CMOS clock? Its register D says "valid RAM and time"
   (bit 7); a machine without one (Firecracker) reads 0 there */
static int rtc_present(void)
{
    static int present = -1;
    if (present < 0)
        present = (cmos(0x0D) & 0x80) != 0;
    return present;
}

static void civil_from_days(int64_t z, int t[3])
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    t[0] = (int)((int64_t)yoe + era * 400 + (m <= 2));
    t[1] = (int)m;
    t[2] = (int)d;
}

/* the CMOS clock's date and time: t[0..5] = year, month (1-12), day,
   hour, minute, second. Without one, KVM's wall clock (UTC). */
void rtc_get(int t[6])
{
    if (!rtc_present()) {
        uint64_t e = kvm_wall_epoch();
        civil_from_days((int64_t)(e / 86400), t);
        t[3] = (int)(e % 86400 / 3600);
        t[4] = (int)(e % 3600 / 60);
        t[5] = (int)(e % 60);
        return;
    }
    for (int i = 0; i < 1000000 && (cmos(0x0A) & 0x80); i++)
        ;                               /* update in progress */
    int sec = cmos(0x00), min = cmos(0x02), hour = cmos(0x04);
    int day = cmos(0x07), mon = cmos(0x08), year = cmos(0x09);
    int b = cmos(0x0B);
    int bcd = !(b & 0x04);
    int pm = hour & 0x80;
    hour = from_bcd(hour & 0x7F, bcd);
    if (!(b & 0x02) && pm)              /* 12-hour clock */
        hour = (hour % 12) + 12;
    t[0] = from_bcd(year, bcd) + 2000;
    t[1] = from_bcd(mon, bcd);
    t[2] = from_bcd(day, bcd);
    t[3] = hour;
    t[4] = from_bcd(min, bcd);
    t[5] = from_bcd(sec, bcd);
}

static void cmos_set(uint8_t reg, uint8_t v)
{
    outb(0x70, reg);
    outb(0x71, v);
}

/* set the CMOS clock (years 2000-2099), in its own BCD or binary form */
void rtc_set(const int t[6])
{
    if (!rtc_present())
        return;
    int b = cmos(0x0B);
    int bcd = !(b & 0x04);
    int v[6] = { t[0] - 2000, t[1], t[2], t[3], t[4], t[5] };
    static const uint8_t regs[6] = { 0x09, 0x08, 0x07, 0x04, 0x02, 0x00 };
    cmos_set(0x0B, (uint8_t)(b | 0x80));     /* hold the updates */
    for (int i = 0; i < 6; i++) {
        int x = v[i];
        if (i == 3 && !(b & 0x02)) {    /* 12-hour clock: 12, 1..11, PM bit */
            int pm = x >= 12;
            x %= 12;
            if (x == 0)
                x = 12;
            x = bcd ? ((x / 10) << 4 | x % 10) : x;
            cmos_set(regs[i], (uint8_t)(x | (pm ? 0x80 : 0)));
            continue;
        }
        cmos_set(regs[i], (uint8_t)(bcd ? ((x / 10) << 4 | x % 10) : x));
    }
    cmos_set(0x0B, (uint8_t)(b & ~0x80));
}

uint64_t rtc_alarm_reach(void)
{
    return !acpi.day_alrm ? 86400 : !acpi.mon_alrm ? 28ull * 86400 : 365ull * 86400;
}

void rtc_alarm_hw(int on, int mon, int mday, int hour, int min, int sec)
{
    if (!rtc_present())
        return;
    int b = cmos(0x0B);
    int bcd = !(b & 0x04);
    if (on) {
        int pm = 0;
        if (!(b & 0x02)) {              /* 12-hour clock */
            pm = hour >= 12;
            hour %= 12;
            if (hour == 0)
                hour = 12;
        }
        cmos_set(0x01, (uint8_t)(bcd ? ((sec / 10) << 4 | sec % 10) : sec));
        cmos_set(0x03, (uint8_t)(bcd ? ((min / 10) << 4 | min % 10) : min));
        cmos_set(0x05, (uint8_t)((bcd ? ((hour / 10) << 4 | hour % 10) : hour) | (pm ? 0x80 : 0)));
        if (acpi.day_alrm)
            cmos_set(acpi.day_alrm, (uint8_t)(bcd ? ((mday / 10) << 4 | mday % 10) : mday));
        if (acpi.mon_alrm)
            cmos_set(acpi.mon_alrm, (uint8_t)(bcd ? ((mon / 10) << 4 | mon % 10) : mon));
        cmos_set(0x0B, (uint8_t)(b | 0x20));    /* AIE */
    } else {
        cmos_set(0x0B, (uint8_t)(b & ~0x20));
    }
    cmos(0x0C);                         /* (a flag left from before: cleared) */
}

int64_t days_from_civil_k(int64_t y, unsigned m, unsigned d)
{
    return days_from_civil(y, m, d);
}

uint64_t rtc_epoch(void)
{
    int t[6];
    rtc_get(t);
    int64_t days = days_from_civil(t[0], (unsigned)t[1], (unsigned)t[2]);
    return (uint64_t)(days * 86400 + t[3] * 3600 + t[4] * 60 + t[5]);
}

/* Rainyday armv6: the BCM2835 of a Raspberry Pi 1 or Zero ("BCM2835 ARM
   Peripherals"; its device tree bindings): the interrupt controller, the
   system timer, the watchdog that restarts it and turns it off, the random
   numbers, the mailbox to its firmware, the SD card's controller. An interrupt's number here: 32 times its bank (0 the ARM's own,
   1 and 2 the chip's) and its place there. */
#include <stdint.h>
#include "asm/clock.h"
#include "asm/io.h"
#include "asm/irq.h"
#include "asm/smp.h"
#include "../../kprintf.h"
#include "../../mm.h"
#include "../../random.h"
#include "../../lib/fdt.h"
#include "asm/layout.h"
#include "asm/sdhci.h"
#include "asm/vfio_platform.h"
#include "../common/common.h"
#include "../arm/arm.h"
#include "bcm2835.h"

static volatile uint8_t *regs_of(const char *compatible)
{
    uint64_t a, n;
    int node = fdt_find(0, compatible);
    return node >= 0 && fdt_reg(node, 0, &a, &n) == 0 ? ioremap(a, n) : 0;
}

/* ---- the interrupt controller ---- */

#define NIRQ  96
#define NLINE 32
static const uint8_t pending[3] = { 0x00, 0x04, 0x08 }, enable[3] = { 0x18, 0x10, 0x14 }, disable[3] = { 0x24, 0x1C, 0x20 };
static volatile uint8_t *ic;
static struct line { int irq; void (*fn)(void); void (*fn_arg)(void *); void *arg; } lines[NLINE];
static uint32_t counts[NIRQ];
static int timer_line = -1;
static uint32_t on[3];                  /* what is let through */

int irq_spec(const uint32_t *c, int n, int *level)
{
    *level = 1;
    return n == 2 && c[0] < 3 && c[1] < 32 ? (int)(c[0] * 32 + c[1]) : -1;
}

int bcm2835_irq_init(void)
{
    ic = regs_of("brcm,bcm2835-armctrl-ic");
    for (int b = 0; ic && b < 3; b++)
        writel(0xFFFFFFFF, ic + disable[b]);
    if (ic)
        writel(0, ic + 0x0C);           /* (and no FIQ, should the firmware have used one) */
    return ic ? 0 : -1;
}

void irq_unmask(int irq)
{
    if (ic && irq > 0 && irq < NIRQ) {
        on[irq / 32] |= 1u << irq % 32;
        writel(1u << irq % 32, ic + enable[irq / 32]);
    }
}

void irq_mask(int irq)
{
    if (ic && irq > 0 && irq < NIRQ) {
        on[irq / 32] &= ~(1u << irq % 32);
        writel(1u << irq % 32, ic + disable[irq / 32]);
    }
}

void bcm2835_irqs_off(void)
{
    for (int b = 0; ic && b < 3; b++)
        writel(0xFFFFFFFF, ic + disable[b]);
}

void bcm2835_irqs_on(void)
{
    bcm2835_irqs_off();
    for (int b = 0; ic && b < 3; b++)
        writel(on[b], ic + enable[b]);
}

void irq_edge(int irq) { (void)irq; }   /* (all of them levels) */

static int add(int irq, void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    for (int i = 0; irq > 0 && irq < NIRQ && i < NLINE; i++)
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
void ipi_send(int cpu, int what) { (void)cpu; (void)what; }

static int one(int irq, int user)       /* 0: nobody's */
{
    int any = 0;
    counts[irq]++;
    if (irq == timer_line) {
        bcm2835_timer_ack();
        timer_irq(user);
        return 1;
    }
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
    return any;
}

void irq_handle(int user)
{
    for (int b = 0; b < 3; b++) {
        uint32_t p = readl(ic + pending[b]);
        if (b == 0)
            p &= 0xFF;                  /* (above: what the other two have) */
        for (; p; p &= p - 1) {
            int irq = b * 32 + __builtin_ctz(p);
            if (!one(irq, user))
                irq_mask(irq);          /* (it would come again for ever) */
        }
    }
}

uint64_t irq_total(void)
{
    uint64_t t = 0;
    for (int i = 0; i < NIRQ; i++)
        t += counts[i];
    return t;
}

long arch_interrupts(char *buf, size_t n)
{
    long len = ksnprintf(buf, n, "           CPU0  \n");
    for (int i = 0; i < NIRQ && len < (long)n; i++)
        if (counts[i])
            len += ksnprintf(buf + len, n - (size_t)len, "%3d: %10u  ARMCTRL  %s\n", i, counts[i],
                             i == timer_line ? "system timer" : "device");
    return len;
}

/* ---- the system timer: 64 bits at 1 MHz, and four words its low half is compared with ---- */

#define ST_CS  0x00                     /* which matched (written: seen) */
#define ST_CLO 0x04
#define ST_C3  0x18
static volatile uint8_t *st;

/* One read (they are slow): the upper half counted here, as the kernel looks
   far more often than the lower one wraps (71 minutes; a tick is never
   further away than 1/HZ). One CPU, interrupts masked: nobody in between. */
uint64_t cycles(void)
{
    static uint32_t hi, last;
    if (!st)
        return 0;
    uint32_t lo = readl(st + ST_CLO);
    if (lo < last)
        hi++;
    last = lo;
    return (uint64_t)hi << 32 | lo;
}

void arch_init_clock(void)
{
    st = regs_of("brcm,bcm2835-system-timer");
    clock_start(st ? fdt_u32(fdt_find(0, "brcm,bcm2835-system-timer"), "clock-frequency", 1000000) : 0, "the system timer");
}

void bcm2835_timer_ack(void)
{
    writel(1 << 3, st + ST_CS);
}

/* (it fires when the counter passes the value, so one it has passed is set again, later) */
void timer_set(uint64_t at)
{
    for (uint32_t more = 2; ; more *= 2) {
        writel((uint32_t)at, st + ST_C3);
        if ((int64_t)(cycles() - at) < 0 || (readl(st + ST_CS) & 1 << 3))
            return;
        at = cycles() + more;
    }
}

void timer_cpu_setup(void)
{
    int level;
    if (timer_line < 0) {
        timer_line = fdt_irq(fdt_find(0, "brcm,bcm2835-system-timer"), 3, &level);      /* (0 and 2 are the GPU's) */
        bcm2835_timer_ack();
        irq_unmask(timer_line);
    }
}

/* ---- the power manager's watchdog ---- */

#define PM_RSTC   0x1C
#define PM_RSTS   0x20
#define PM_WDOG   0x24
#define PM_PASS   0x5A000000u
#define PM_HALT   0x555u                /* "partition 63": the firmware stays off */

/* the chip starts again in 150 us, off for good or not; returns if it has no watchdog */
void bcm2835_reset(int off)
{
    volatile uint8_t *pm = regs_of("brcm,bcm2835-pm");
    if (!pm)
        pm = regs_of("brcm,bcm2835-pm-wdt");
    if (!pm)
        return;
    writel(PM_PASS | (readl(pm + PM_RSTS) & 0xFFFFFAAAu & 0xFFFFFF) | (off ? PM_HALT : 0), pm + PM_RSTS);
    writel(PM_PASS | 10, pm + PM_WDOG);
    writel(PM_PASS | (readl(pm + PM_RSTC) & 0xFFFFCF & 0xFFFFFF) | 0x20, pm + PM_RSTC);
    for (uint64_t until = clock_ns() + 1000000000; clock_ns() < until; )
        ;
}

/* ---- random numbers ---- */

int arch_random_word(uint64_t *v)
{
    static volatile uint8_t *rng;
    static int tried;
    if (!tried++ && (rng = regs_of("brcm,bcm2835-rng"))) {
        writel(0x40000, rng + 4);       /* (the first numbers thrown away) */
        writel(1, rng);
    }
    uint32_t w[2];
    for (int i = 0; i < 2; i++) {
        int k = 0;
        while (rng && !(readl(rng + 4) >> 24) && k++ < 100000)
            ;
        if (!rng || k > 100000)
            return 0;
        w[i] = readl(rng + 8);
    }
    *v = w[0] | (uint64_t)w[1] << 32;
    return 1;
}

/* ---- the firmware's mailbox: "properties", asked for in memory both see
   ("Mailbox property interface" in the Raspberry Pi's firmware wiki) ---- */

#define MB_READ    0x00
#define MB_STATE   0x18
#define MB_WRITE   0x20
#define MB_STATE_W 0x38
#define MB_FULL    (1u << 31)
#define MB_EMPTY   (1u << 30)
#define MB_PROPS   8

static uint32_t props[40] __attribute__((aligned(32)));  /* (lines of 32 bytes of their own: nothing else is in them) */

static void props_to_memory(void)       /* written back and forgotten, what of it the cache has */
{
    for (uint32_t a = (uint32_t)(unsigned long)props, end = a + sizeof props; a < end; a += 32)
        write_cp(a, 0, c7, c14, 1);
    dsb_sy();
}

/* n words of tags at props[2]; 0: answered */
static int mailbox(int n)
{
    static volatile uint8_t *mb;
    int l;
    if (!mb && !(mb = regs_of("brcm,bcm2835-mbox")))
        return -1;
    /* where the firmware sees our RAM: the tree's dma-ranges begin with it */
    const void *r = fdt_prop(fdt_path("/soc"), "dma-ranges", &l);
    uint32_t bus = r && l >= 12 ? (uint32_t)fdt_cells(r, 1) : 0x40000000;
    uint32_t at = (uint32_t)image_phys(props) + bus;
    props[0] = (uint32_t)(n + 3) * 4;
    props[1] = 0;
    props[2 + n] = 0;
    props_to_memory();
    int k = 0;
    while ((readl(mb + MB_STATE_W) & MB_FULL) && k++ < 1000000)
        ;
    writel(at | MB_PROPS, mb + MB_WRITE);
    for (k = 0; k < 10000000; k++)      /* (no clock runs yet when the screen is asked for: some seconds) */
        if (!(readl(mb + MB_STATE) & MB_EMPTY) && readl(mb + MB_READ) == (at | MB_PROPS)) {
            props_to_memory();
            return props[1] == 0x80000000u ? 0 : -1;
        }
    return -1;
}

static int tag(int n, uint32_t id, uint32_t words, uint32_t a, uint32_t b)     /* its value: at props[2 + n + 3] */
{
    props[2 + n] = id;
    props[2 + n + 1] = words * 4;
    props[2 + n + 2] = 0;
    props[2 + n + 3] = a;
    if (words > 1)
        props[2 + n + 4] = b;
    return n + 3 + (int)words;
}

/* a screen of the size the display is driven at, or 1024x768 */
uint64_t arch_boot_fb(uint32_t *w, uint32_t *h, uint32_t *pitch)
{
    *w = 1024, *h = 768;
    if (mailbox(tag(0, 0x40003, 2, 0, 0)) == 0 && props[5] >= 640 && props[6] >= 400 && props[5] <= 1920 && props[6] <= 1200)
        *w = props[5], *h = props[6];
    int n = tag(0, 0x48003, 2, *w, *h); /* the display's, the buffer's */
    n = tag(n, 0x48004, 2, *w, *h);
    int depth = n;
    n = tag(n, 0x48005, 1, 32, 0);
    n = tag(n, 0x48006, 1, 0, 0);       /* blue in the lowest byte */
    int at = n;
    n = tag(n, 0x40001, 2, 4096, 0);    /* the buffer: aligned so; its address and size come back */
    int row = n;
    n = tag(n, 0x40008, 1, 0, 0);
    if (mailbox(n) < 0 || props[2 + depth + 3] != 32 || !props[2 + at + 3])
        return 0;
    *pitch = props[2 + row + 3];
    if (*pitch < *w * 4 || (uint64_t)*pitch * *h > props[2 + at + 4])
        return 0;
    return props[2 + at + 3] & 0x3FFFFFFF;      /* (a bus address: which of the four windows, dropped) */
}

/* ---- devices for driver processes (dev/vfio_platform.c) ---- */

int arch_vfio_platform_on(const char *name)
{
    (void)name;                         /* (the USB controller, the only one: the firmware's device 3) */
    return mailbox(tag(0, 0x28001, 2, 3, 3)) == 0 && (props[6] & 3) == 1 ? 0 : -1;     /* (on, and waited for) */
}

void arch_dma_uncached(uint64_t pa, uint64_t n)
{
    for (uint32_t a = (uint32_t)(unsigned long)P2V(pa), end = a + (uint32_t)n; a < end; a += 32)
        write_cp(a, 0, c7, c14, 1);
    dsb_sy();
}

/* ---- the SD card's controller: the Arasan one, which any Raspberry Pi of
   the time has, and whose third function reaches the card's pins. (The tree
   gives the card to the other controller and this one to the Wi-Fi.) ---- */

static void pin(volatile uint8_t *gpio, int n, uint32_t fn)
{
    volatile uint8_t *r = gpio + n / 10 * 4;
    writel((readl(r) & ~(7u << n % 10 * 3)) | fn << n % 10 * 3, r);
}

int arch_sdhci(volatile uint8_t **regs, int *irq, uint32_t *hz)
{
    int node = fdt_find(0, "brcm,bcm2835-sdhci"), level;
    volatile uint8_t *gpio = regs_of("brcm,bcm2835-gpio");
    uint64_t a, size;
    if (node < 0)                       /* (disabled, on a board without Wi-Fi: found by its place) */
        node = fdt_path("/soc/mmc@7e300000");
    if (node < 0 || !gpio || fdt_reg(node, 0, &a, &size) < 0 || !(*regs = ioremap(a, size)))
        return -1;
    for (int n = 34; n < 40; n++)       /* the Wi-Fi's pins, if they are this controller's now: let go */
        if ((readl(gpio + 12) >> n % 10 * 3 & 7) == 7)
            pin(gpio, n, 0);
    for (int n = 48; n < 54; n++)
        pin(gpio, n, 7);
    *irq = fdt_irq(node, 0, &level);
    if (*irq < 0)
        *irq = 0;
    /* its clock, number 1: on (the firmware reads the card by the other one,
       and a board without Wi-Fi may have it off), and how fast */
    mailbox(tag(0, 0x38001, 2, 1, 1));
    *hz = mailbox(tag(0, 0x30002, 2, 1, 0)) == 0 ? props[6] : 0;
    if (!*hz) {
        int n = tag(0, 0x38002, 3, 1, 100000000);
        props[7] = 0;                   /* (the rest of the chip not made faster for it) */
        *hz = mailbox(n) == 0 ? props[6] : 0;
    }
    if (!*hz)
        *hz = 250000000;                /* (the fastest it is run at: slower than thought does no harm) */
    return 0;
}

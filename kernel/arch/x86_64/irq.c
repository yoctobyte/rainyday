/* Gibux x86-64: legacy PICs, the PIT timer and the CMOS real-time clock. */
#include <stdint.h>
#include "io.h"
#include "irq.h"
#include "../../console.h"
#include "../../proc.h"
#include "../../panic.h"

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

void irq_init(void)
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

void irq_unmask(int irq)
{
    if (irq < 8) {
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
    if ((irq == 7 || irq == 15) && spurious(irq))
        return;
    switch (irq) {
    case IRQ_TIMER:
        timer_tick(from_user);
        break;
    case IRQ_COM1:
        console_irq();
        break;
    default:
        for (int i = 0; i < PER_IRQ && handlers[irq][i]; i++)
            handlers[irq][i]();
        break;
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

uint64_t rtc_epoch(void)
{
    while (cmos(0x0A) & 0x80)           /* update in progress */
        ;
    int sec = cmos(0x00), min = cmos(0x02), hour = cmos(0x04);
    int day = cmos(0x07), mon = cmos(0x08), year = cmos(0x09);
    int b = cmos(0x0B);
    int bcd = !(b & 0x04);
    int pm = hour & 0x80;
    sec = from_bcd(sec, bcd);
    min = from_bcd(min, bcd);
    hour = from_bcd(hour & 0x7F, bcd);
    day = from_bcd(day, bcd);
    mon = from_bcd(mon, bcd);
    year = from_bcd(year, bcd) + 2000;
    if (!(b & 0x02) && pm)              /* 12-hour clock */
        hour = (hour % 12) + 12;
    int64_t days = days_from_civil(year, (unsigned)mon, (unsigned)day);
    return (uint64_t)(days * 86400 + hour * 3600 + min * 60 + sec);
}

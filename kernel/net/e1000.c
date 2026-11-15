/* Gibux: Intel's gigabit cards as the hypervisors present them, written
   from Intel's manuals (the PCI/PCI-X family developer's manual for the
   8254x, the 82574 datasheet): e1000 (82540EM, QEMU's default and
   VirtualBox's; 82545EM, VMware's; 82543GC and 82544, older VirtualBox
   choices) and e1000e (82574L: QEMU's e1000e, VMware's). Both families
   take the same legacy descriptors, which is all this uses; igb (the 82576
   datasheet, and the I210's: QEMU's igb, and the I210/I211 and I350 of
   many boards) keeps its queue registers elsewhere, must have them turned
   on, and sends from legacy descriptors too, but receives into "advanced"
   one-buffer ones (SRRCTL type 1: QEMU's igb writes no other kind back,
   and the cards all take it). A ring of 64
   receive buffers and one of 64 to send from, in the kernel image
   (physically contiguous), registers memory mapped (BAR 0).
   The chipset's own MAC with its PHY beside it (the 82579 datasheet, and
   the I217/I218/I219 that follow it: "PCH"; boards from 2011 on) takes
   legacy descriptors as the 82574 does. What differs: it has no EERD (the
   NVM is in the chipset's flash, and the card loads the address into
   RAR0 itself), it shares the PHY with the management engine (software
   takes the semaphore, EXTCNF_CTRL.SWFLAG, around the reset), and after a
   reset it says when its NVM is loaded (STATUS.LAN_INIT_DONE). Written
   from the datasheet and not yet run on such a board. */
#include <stdint.h>
#include "net.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../dev/pci.h"
#include "asm/clock.h"
#include "../mm.h"
#include "../dev/dma.h"
#include "asm/io.h"
#include "asm/barrier.h"
#include "asm/cpu.h"

#define INTEL 0x8086
static const uint16_t models[] = {
    0x100E,                             /* 82540EM */
    0x100F, 0x1011,                     /* 82545EM copper, fibre */
    0x1004,                             /* 82543GC copper */
    0x1008, 0x100C,                     /* 82544EI, 82544GC */
    0x1026,                             /* 82545GM */
    0x10D3,                             /* 82574L (e1000e) */
    /* PCH */
    0x1502, 0x1503,                     /* 82579LM, 82579V */
    0x153A, 0x153B,                     /* I217-LM, I217-V */
    0x155A, 0x1559, 0x15A0, 0x15A1, 0x15A2, 0x15A3,                   /* I218 */
    0x156F, 0x1570, 0x15B7, 0x15B8, 0x15B9, 0x15BB, 0x15BC, 0x15BD, 0x15BE,
    0x15D6, 0x15D7, 0x15D8, 0x15E3,                                   /* I219 */
    /* igb */
    0x10C9, 0x10E6, 0x10E7, 0x10E8, 0x1526, 0x150A, 0x1518, 0x150D,   /* 82576 */
    0x1533, 0x1536, 0x1537, 0x1538, 0x157B, 0x157C,                   /* I210 */
    0x1539,                                                           /* I211 */
    0x1521, 0x1522, 0x1523, 0x1524,                                   /* I350 */
};

static int is_pch(uint16_t id)
{
    return id == 0x1502 || id == 0x1503 || id == 0x153A || id == 0x153B || id == 0x155A || id == 0x1559
        || (id >= 0x15A0 && id <= 0x15A3) || id == 0x156F || id == 0x1570 || (id >= 0x15B7 && id <= 0x15BE)
        || (id >= 0x15D6 && id <= 0x15D8) || id == 0x15E3;
}

static int is_igb(uint16_t id)
{
    return ((id >= 0x10C9 && id <= 0x10E8 && id != 0x10D3) || id >= 0x1500) && !is_pch(id);
}

#define CTRL   0x0000
#define STATUS 0x0008
#define EERD   0x0014
#define ICR    0x00C0                   /* interrupt causes (read: and clear) */
#define IMS    0x00D0                   /* ... to raise an interrupt for */
#define IMC    0x00D8
#define RCTL   0x0100
#define TCTL   0x0400
#define TIPG   0x0410
#define RDBAL  0x2800
#define RDBAH  0x2804
#define RDLEN  0x2808
#define RDH    0x2810
#define RDT    0x2818
#define TDBAL  0x3800
#define TDBAH  0x3804
#define TDLEN  0x3808
#define TDH    0x3810
#define TDT    0x3818
#define CTRL_EXT 0x0018
#define EXTCNF_CTRL 0x0F00              /* PCH: bit 5, SWFLAG: software has the PHY (not the ME) */
#define MDIC   0x0020                   /* the PHY's registers: data, register, PHY, op, ready */
#define SRRCTL 0xC00C                   /* igb: queue 0's receive buffer size and descriptor type */
#define RXDCTL 0xC028                   /* igb: queue 0 on (bit 25) */
#define TXDCTL 0xE028
#define QUEUE_ENABLE (1u << 25)
#define MTA    0x5200                   /* the multicast table: 128 words */
#define RAL0   0x5400
#define RAH0   0x5404

#define CTRL_ASDE   (1u << 5)           /* speed: detect it */
#define CTRL_SLU    (1u << 6)           /* set link up */
#define CTRL_RST    (1u << 26)
#define STATUS_LU   (1u << 1)
#define STATUS_LAN_INIT_DONE (1u << 9)  /* PCH: the NVM loaded after a reset (cleared by software) */
#define SWFLAG      (1u << 5)
#define DRV_LOAD    (1u << 28)          /* CTRL_EXT: a driver has the card (for the firmware) */
#define RCTL_EN     (1u << 1)
#define RCTL_BAM    (1u << 15)          /* broadcasts too */
#define RCTL_SECRC  (1u << 26)          /* strip the CRC */
#define TCTL_EN     (1u << 1)
#define TCTL_PSP    (1u << 3)           /* pad short packets */
#define INT_TXDW    (1u << 0)
#define INT_LSC     (1u << 2)           /* the link changed */
#define INT_RXDMT0  (1u << 4)
#define INT_RXO     (1u << 6)
#define INT_RXT0    (1u << 7)
#define TX_EOP      0x01
#define TX_IFCS     0x02                /* the card adds the CRC */
#define TX_RS       0x08                /* report when sent */
#define DD          0x01                /* (both rings) the card is done with it */

#define NRX   64
#define NTX   64
#define BUFSZ 2048

struct rx_desc {
    uint64_t addr;
    uint16_t length, checksum;
    volatile uint8_t status;
    uint8_t errors;
    uint16_t special;
};

/* igb's advanced one-buffer receive descriptor: read as the buffer's and
   a header buffer's addresses (0), written back as packet information,
   status and errors (DD bit 0, EOP bit 1, errors from bit 20), length */
struct rx_adv {
    uint32_t info, rss;
    volatile uint32_t status_error;
    uint16_t length, vlan;
};

struct tx_desc {
    uint64_t addr;
    uint16_t length;
    uint8_t cso, cmd;
    volatile uint8_t status;
    uint8_t css;
    uint16_t special;
};

static struct rx_desc rx[NRX] __attribute__((aligned(128)));
static struct tx_desc tx[NTX] __attribute__((aligned(128)));
static uint8_t rxbuf[NRX][BUFSZ] __attribute__((aligned(16)));
static uint8_t txbuf[NTX][BUFSZ] __attribute__((aligned(16)));
static volatile uint8_t *regs;
static unsigned rx_next, tx_tail;
static int e1000e, igb, pch;

static void delay_us(uint64_t us);

/* igb keeps queue 0's ring registers at 0xC000 (receive) and 0xE000 (send) */
static int at(int off)
{
    if (igb && off >= 0x2800 && off < 0x2900)
        return 0xC000 + (off - 0x2800);
    if (igb && off >= 0x3800 && off < 0x3900)
        return 0xE000 + (off - 0x3800);
    return off;
}

static uint32_t rd(int off)
{
    return readl(regs + at(off));
}

static void wr(int off, uint32_t v)
{
    writel(v, regs + at(off));
}

/* igb: a queue's enable bit, set and seen */
static void queue_on(int reg)
{
    wr(reg, rd(reg) | QUEUE_ENABLE);
    for (int i = 0; i < 1000 && !(rd(reg) & QUEUE_ENABLE); i++)
        delay_us(10);
}

static void delay_us(uint64_t us)
{
    uint64_t until = clock_ns() + us * 1000;
    while (clock_ns() < until)
        cpu_relax();
}

/* write a PHY register (PHY 1, the only one); -1: no answer */
static int phy_write(int reg, uint16_t v)
{
    wr(MDIC, v | (uint32_t)reg << 16 | 1u << 21 | 1u << 26);
    for (int i = 0; i < 1000; i++) {
        uint32_t m = rd(MDIC);
        if (m & (1u << 28))
            return m & (1u << 30) ? -1 : 0;
        delay_us(10);
    }
    return -1;
}

/* a word of the EEPROM (where the MAC address is kept) */
static int eeprom(int addr, uint16_t *out)
{
    /* the 8254x: start bit 0, done bit 4, address from bit 8; the 82574:
       done bit 1, address from bit 2 */
    int newer = e1000e || igb;
    uint32_t done = newer ? 2 : 0x10;
    wr(EERD, newer ? (uint32_t)addr << 2 | 1 : (uint32_t)addr << 8 | 1);
    for (int i = 0; i < 10000; i++) {
        uint32_t v = rd(EERD);
        if (v & done) {
            *out = (uint16_t)(v >> 16);
            return 0;
        }
        delay_us(1);
    }
    return -1;
}

/* igb: frames the card has written back, the descriptors armed again */
static void rx_frames_adv(void)
{
    for (;;) {
        struct rx_adv *a = (struct rx_adv *)&rx[rx_next];
        uint32_t se = a->status_error;
        if (!(se & DD))
            break;
        uint16_t len = a->length;
        if ((se & 0x02) && !(se >> 20) && len) {
            netif.rx_packets++;
            netif.rx_bytes += len;
            net_rx(rxbuf[rx_next], len);
        }
        uint64_t pa = dma_addr(rxbuf[rx_next]);
        memcpy(a, &pa, sizeof pa);      /* the buffer; the header address 0, DD clear */
        a->status_error = 0;
        a->length = a->vlan = 0;
        dma_wmb();
        wr(RDT, rx_next);
        rx_next = (rx_next + 1) % NRX;
    }
}

static void rx_frames(void)
{
    if (igb) {
        rx_frames_adv();
        return;
    }
    while (rx[rx_next].status & DD) {
        struct rx_desc *d = &rx[rx_next];
        uint16_t len = d->length;
        if ((d->status & 0x02) && !d->errors && len) {     /* (EOP: a whole frame) */
            netif.rx_packets++;
            netif.rx_bytes += len;
            net_rx(rxbuf[rx_next], len);
        }
        d->status = 0;
        dma_wmb();
        wr(RDT, rx_next);               /* the card may fill it again */
        rx_next = (rx_next + 1) % NRX;
    }
}

static void e1000_irq(void)
{
    uint32_t cause = rd(ICR);           /* (reading acknowledges) */
    if (cause & INT_LSC)
        netif.up = (rd(STATUS) & STATUS_LU) != 0;
    rx_frames();
}

static int e1000_send(const void *frame, size_t len)
{
    if (len > BUFSZ)
        return -1;
    struct tx_desc *d = &tx[tx_tail];
    if (d->cmd && !(d->status & DD))
        return -1;                      /* the ring is full */
    memcpy(txbuf[tx_tail], frame, len);
    d->addr = dma_addr(txbuf[tx_tail]);
    d->length = (uint16_t)len;
    d->cso = d->css = 0;
    d->special = 0;
    d->status = 0;
    d->cmd = TX_EOP | TX_IFCS | TX_RS;
    dma_wmb();
    tx_tail = (tx_tail + 1) % NTX;
    wr(TDT, tx_tail);
    netif.tx_packets++;
    netif.tx_bytes += len;
    return 0;
}

static int card(struct pci_dev *d)
{
    uint32_t bar0 = pci_bar(d, 0);
    if (bar0 & 1)
        return -1;
    uint64_t base = bar0 & ~0xFu;
    if ((bar0 & 6) == 4)
        base |= (uint64_t)pci_bar(d, 1) << 32;
    if (!base || !(regs = ioremap(base, 0x20000)))     /* (its 128 KiB of registers) */
        return -1;
    pch = is_pch(d->device);
    e1000e = d->device == 0x10D3 || pch;
    igb = is_igb(d->device);
    pci_enable_mem_and_dma(d);

    wr(IMC, 0xFFFFFFFFu);
    if (pch) {                          /* the PHY ours, not the management engine's, for the reset */
        wr(EXTCNF_CTRL, rd(EXTCNF_CTRL) | SWFLAG);
        for (int i = 0; i < 1000 && !(rd(EXTCNF_CTRL) & SWFLAG); i++) {
            delay_us(1000);
            wr(EXTCNF_CTRL, rd(EXTCNF_CTRL) | SWFLAG);
        }
        if (!(rd(EXTCNF_CTRL) & SWFLAG))
            kprintf("gibux: e1000e: the PHY semaphore stayed the firmware's\n");
    }
    wr(CTRL, rd(CTRL) | CTRL_RST);
    delay_us(pch ? 20000 : 2000);
    for (int i = 0; i < 1000 && (rd(CTRL) & CTRL_RST); i++)
        delay_us(10);
    if (pch) {
        for (int i = 0; i < 1500 && !(rd(STATUS) & STATUS_LAN_INIT_DONE); i++)
            delay_us(100);
        wr(STATUS, rd(STATUS) & ~STATUS_LAN_INIT_DONE);
        wr(EXTCNF_CTRL, rd(EXTCNF_CTRL) & ~SWFLAG);
    }
    wr(IMC, 0xFFFFFFFFu);
    rd(ICR);
    /* the link: up, speed found by itself (clear LRST, PHY reset, ILOS, VME) */
    wr(CTRL, (rd(CTRL) | CTRL_SLU | CTRL_ASDE) & ~((1u << 3) | (1u << 31) | (1u << 7) | (1u << 30)));

    /* the address: in RAR0 if loaded there (Address Valid), else the EEPROM */
    uint32_t ral = rd(RAL0), rah = rd(RAH0);
    if (rah & (1u << 31)) {
        for (int i = 0; i < 4; i++)
            netif.mac[i] = (uint8_t)(ral >> (8 * i));
        netif.mac[4] = (uint8_t)rah;
        netif.mac[5] = (uint8_t)(rah >> 8);
    } else {
        if (pch)
            return -1;                  /* (its NVM is not read by EERD: no address, no card) */
        for (int i = 0; i < 3; i++) {
            uint16_t w;
            if (eeprom(i, &w) < 0)
                return -1;
            netif.mac[2 * i] = (uint8_t)w;
            netif.mac[2 * i + 1] = (uint8_t)(w >> 8);
        }
        wr(RAL0, netif.mac[0] | netif.mac[1] << 8 | netif.mac[2] << 16 | (uint32_t)netif.mac[3] << 24);
        wr(RAH0, netif.mac[4] | netif.mac[5] << 8 | (1u << 31));
    }
    for (int i = 0; i < 128; i++)
        wr(MTA + 4 * i, 0);
    /* igb: the link only comes up once autonegotiation is (re)started in
       the PHY (BMCR: autonegotiation on, restart) */
    if (igb)
        phy_write(0, 0x1000 | 0x0200 | 0x0100 | 0x0040);

    memset(rx, 0, sizeof rx);
    for (int i = 0; i < NRX; i++)
        rx[i].addr = dma_addr(rxbuf[i]);
    uint64_t pa = dma_addr(rx);
    wr(RDBAL, (uint32_t)pa);
    wr(RDBAH, (uint32_t)(pa >> 32));
    wr(RDLEN, sizeof rx);
    wr(RDH, 0);
    if (igb) {                          /* 2 KiB buffers, advanced one-buffer descriptors; the queue on */
        wr(SRRCTL, 2 | 1u << 25);
        queue_on(RXDCTL);
    }
    wr(RDT, NRX - 1);
    rx_next = 0;
    wr(RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC);         /* (buffers of 2048: size code 0) */

    memset(tx, 0, sizeof tx);
    pa = dma_addr(tx);
    wr(TDBAL, (uint32_t)pa);
    wr(TDBAH, (uint32_t)(pa >> 32));
    wr(TDLEN, sizeof tx);
    wr(TDH, 0);
    wr(TDT, 0);
    if (igb)
        queue_on(TXDCTL);
    if (igb || pch)
        wr(CTRL_EXT, rd(CTRL_EXT) | DRV_LOAD);
    tx_tail = 0;
    wr(TCTL, TCTL_EN | TCTL_PSP | 0x10u << 4 | 0x40u << 12);   /* collision threshold, distance */
    wr(TIPG, 10 | 8u << 10 | 6u << 20);                        /* the gaps, for copper */

    int msi = pci_irq(d, e1000_irq);
    wr(IMS, INT_RXT0 | INT_RXO | INT_RXDMT0 | INT_LSC | INT_TXDW);
    rd(ICR);
    netif.send = e1000_send;
    kprintf("gibux: %s at %d:%d.%d (%s), mac %02x:%02x:%02x:%02x:%02x:%02x, link %s\n",
            igb ? "igb" : pch ? "e1000e (PCH)" : e1000e ? "e1000e" : "e1000", d->bus, d->dev, d->fn, msi ? "MSI" : "its interrupt line",
            netif.mac[0], netif.mac[1], netif.mac[2], netif.mac[3], netif.mac[4], netif.mac[5],
            rd(STATUS) & STATUS_LU ? "up" : "down");
    return 0;
}

/* the first such card */
int e1000_init(void)
{
    struct pci_dev d;
    for (unsigned i = 0; i < sizeof models / sizeof models[0]; i++)
        if (pci_find(INTEL, models[i], &d) == 0 && card(&d) == 0) {
            pci_claim(&d, "e1000");
            return 0;
        }
    return -1;
}

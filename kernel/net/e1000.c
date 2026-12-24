/* Rainyday: Intel's gigabit cards as the hypervisors present them, written
   from Intel's manuals (the PCI/PCI-X family developer's manual for the
   8254x, the 82574 datasheet): e1000 (82540EM, QEMU's default and
   VirtualBox's; 82545EM, VMware's; 82543GC and 82544, older VirtualBox
   choices) and e1000e (82574L: QEMU's e1000e, VMware's). Both families
   take the same legacy descriptors, which is all this uses; igb (the 82576
   datasheet, and the I210's: QEMU's igb, and the I210/I211 and I350 of
   many boards) keeps its queue registers elsewhere, must have them turned
   on, and sends from legacy descriptors too, but receives into "advanced"
   one-buffer ones (SRRCTL type 1: QEMU's igb writes no other kind back,
   and the cards all take it). Up to four cards, each an interface
   (eth0, eth1, ...): a ring of 64 receive buffers and one of 64 to send
   from for each, registers memory mapped (BAR 0).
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
#include "../endian.h"
#include "../dev/pci.h"
#include "asm/clock.h"
#include "../mm.h"
#include "../dev/dma.h"
#include "asm/io.h"
#include "asm/barrier.h"
#include "asm/cpu.h"
#include "../fs.h"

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

/* I217 on (Lynx Point and later): not the 82579 */
static int is_lpt(uint16_t id)
{
    return is_pch(id) && id != 0x1502 && id != 0x1503;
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
/* PCH (Linux's e1000_initialize_hw_bits_ich8lan: bits the datasheet wants
   set, without which the send side may stall) */
#define TXDCTL0 0x3828
#define TXDCTL1 0x3928
#define TARC0  0x3840
#define TARC1  0x3940
#define RFCTL  0x5008
#define FEXTNVM6 0x0010                 /* bit 8: the PLL clock requested (the I218 hang workaround) */
#define KMRNCTRLSTA 0x0034              /* the MAC-PHY interface's registers: offset 20:16, read 21, data 15:0 */
#define KMRN_K1_CONFIG 0x7
#define KMRN_K1_ENABLE 0x0002
#define PBECCSTS 0x100C                 /* Lynx Point on: the packet buffer's ECC (bit 16) */
#define QUEUE_ENABLE (1u << 25)
#define MTA    0x5200                   /* the multicast table: 128 words */
#define RAL0   0x5400
#define RAH0   0x5404

#define CTRL_ASDE   (1u << 5)           /* speed: detect it */
#define CTRL_SLU    (1u << 6)           /* set link up */
#define CTRL_RST    (1u << 26)
#define CTRL_MEHE   (1u << 19)          /* (with the ECC: memory errors handled) */
#define TCTL_MULR   (1u << 28)
#define STATUS_LU   (1u << 1)
#define STATUS_SPEED_1000 (1u << 7)
#define STATUS_LAN_INIT_DONE (1u << 9)  /* PCH: the NVM loaded after a reset (cleared by software) */
#define SWFLAG      (1u << 5)
#define DRV_LOAD    (1u << 28)          /* CTRL_EXT: a driver has the card (for the firmware) */
#define RCTL_EN     (1u << 1)
#define RCTL_MPE    (1u << 4)           /* every multicast (IPv6's neighbour discovery) */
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

#define NRX   256                         /* as Linux's e1000e: a 256 KiB TCP window arrives in one burst (0081) */
#define NTX   256
#define BUFSZ 2048

/* (little-endian, as the card reads and writes them) */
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

/* a card: its rings (in the card's struct, in the kernel image), its
   buffers (contiguous pages), its interface */
#define NCARD 4

struct card {
    struct rx_desc rx[NRX] __attribute__((aligned(128)));
    struct tx_desc tx[NTX] __attribute__((aligned(128)));
    uint8_t *rxbuf, *txbuf;             /* NRX and NTX buffers of BUFSZ */
    volatile uint8_t *regs;
    unsigned rx_next, tx_tail;
    int e1000e, igb, pch, lpt, i218_k1;
    uint64_t tx_stuck_since;            /* the ring full and the card's head still since (ns; 0: not) */
    uint32_t tx_stuck_head;
    unsigned tx_resets;
    uint8_t mac[6];
    struct pci_dev pci;
    struct netdev *dev;
    int live;                           /* its interface up; 0: free, or let go (an eject) */
    int in_irq;                         /* its handler running (a release waits it out) */
    int irq_set, vec;                   /* its interrupt registered; the MSI vector, -1: a line */
    uint64_t regs_pa;                   /* (its registers' mapping kept: taken again, reused) */
};

static struct card cards[NCARD];
static int ncards;

static uint8_t *rxb(struct card *c, unsigned i) { return c->rxbuf + (size_t)i * BUFSZ; }
static uint8_t *txb(struct card *c, unsigned i) { return c->txbuf + (size_t)i * BUFSZ; }

static void delay_us(uint64_t us);

/* igb keeps queue 0's ring registers at 0xC000 (receive) and 0xE000 (send) */
static int at(struct card *c, int off)
{
    if (c->igb && off >= 0x2800 && off < 0x2900)
        return 0xC000 + (off - 0x2800);
    if (c->igb && off >= 0x3800 && off < 0x3900)
        return 0xE000 + (off - 0x3800);
    return off;
}

static uint32_t rd(struct card *c, int off)
{
    return readl(c->regs + at(c, off));
}

static void wr(struct card *c, int off, uint32_t v)
{
    writel(v, c->regs + at(c, off));
}

/* igb: a queue's enable bit, set and seen */
static void queue_on(struct card *c, int reg)
{
    wr(c, reg, rd(c, reg) | QUEUE_ENABLE);
    for (int i = 0; i < 1000 && !(rd(c, reg) & QUEUE_ENABLE); i++)
        delay_us(10);
}

static void delay_us(uint64_t us)
{
    uint64_t until = clock_ns() + us * 1000;
    while (clock_ns() < until)
        cpu_relax();
}

/* write a PHY register (PHY 1, the only one); -1: no answer */
static int phy_write(struct card *c, int reg, uint16_t v)
{
    wr(c, MDIC, v | (uint32_t)reg << 16 | 1u << 21 | 1u << 26);
    for (int i = 0; i < 1000; i++) {
        uint32_t m = rd(c, MDIC);
        if (m & (1u << 28))
            return m & (1u << 30) ? -1 : 0;
        delay_us(10);
    }
    return -1;
}

/* a word of the EEPROM (where the MAC address is kept) */
static int eeprom(struct card *c, int addr, uint16_t *out)
{
    /* the 8254x: start bit 0, done bit 4, address from bit 8; the 82574:
       done bit 1, address from bit 2 */
    int newer = c->e1000e || c->igb;
    uint32_t done = newer ? 2 : 0x10;
    wr(c, EERD, newer ? (uint32_t)addr << 2 | 1 : (uint32_t)addr << 8 | 1);
    for (int i = 0; i < 10000; i++) {
        uint32_t v = rd(c, EERD);
        if (v & done) {
            *out = (uint16_t)(v >> 16);
            return 0;
        }
        delay_us(1);
    }
    return -1;
}

/* igb: frames the card has written back, the descriptors armed again;
   at most a ring's worth per interrupt (a card that keeps setting DD would
   keep the handler here forever: the rest waits for the next one) */
static void rx_frames_adv(struct card *c)
{
    for (int budget = NRX; budget > 0; budget--) {
        struct rx_adv *a = (struct rx_adv *)&c->rx[c->rx_next];
        uint32_t se = to_le32(a->status_error);
        if (!(se & DD))
            break;
        uint16_t len = to_le16(a->length);
        if ((se & 0x02) && !(se >> 20) && len && len <= BUFSZ)     /* (the card's length: bounded) */
            net_rx(c->dev, rxb(c, c->rx_next), len);
        uint64_t pa = to_le64(dma_addr(rxb(c, c->rx_next)));
        memcpy(a, &pa, sizeof pa);      /* the buffer; the header address 0, DD clear */
        a->status_error = 0;
        a->length = a->vlan = 0;
        dma_wmb();
        wr(c, RDT, c->rx_next);
        c->rx_next = (c->rx_next + 1) % NRX;
    }
}

static void rx_frames(struct card *c)
{
    if (c->igb) {
        rx_frames_adv(c);
        return;
    }
    for (int budget = NRX; budget > 0 && (c->rx[c->rx_next].status & DD); budget--) {
        struct rx_desc *d = &c->rx[c->rx_next];   /* (a ring's worth at most, as igb's) */
        uint16_t len = to_le16(d->length);
        if ((d->status & 0x02) && !d->errors && len && len <= BUFSZ)   /* (EOP: a whole frame) */
            net_rx(c->dev, rxb(c, c->rx_next), len);
        d->status = 0;
        dma_wmb();
        wr(c, RDT, c->rx_next);         /* the card may fill it again */
        c->rx_next = (c->rx_next + 1) % NRX;
    }
}

static void i218_k1_workaround(struct card *c);

static void card_irq(struct card *c)
{
    __atomic_add_fetch(&c->in_irq, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&c->live, __ATOMIC_SEQ_CST)) {   /* (a card let go: its line may be shared) */
        uint32_t cause = rd(c, ICR);    /* (reading acknowledges) */
        if (cause & INT_LSC) {          /* the link, not whether it is up (that is ip link's) */
            c->dev->nocarrier = !(rd(c, STATUS) & STATUS_LU);
            vlan_link(c->dev, 0);
            i218_k1_workaround(c);
        }
        rx_frames(c);
    }
    __atomic_sub_fetch(&c->in_irq, 1, __ATOMIC_SEQ_CST);
}

/* (an interrupt handler takes no argument: one for each card) */
static void irq0(void) { card_irq(&cards[0]); }
static void irq1(void) { card_irq(&cards[1]); }
static void irq2(void) { card_irq(&cards[2]); }
static void irq3(void) { card_irq(&cards[3]); }
static void (*const irqs[NCARD])(void) = { irq0, irq1, irq2, irq3 };

/* the ring full: a card that has not moved its head for a second while
   frames wait has hung its send side (Linux: "Detected Hardware Unit
   Hang"): said, with its registers, and the card set up again (as after
   a suspend), so the interface comes back by itself */
static int hw_setup(struct card *c, int first);

static void tx_stuck(struct card *c)
{
    uint64_t now = clock_ns();
    uint32_t head = rd(c, TDH);
    if (!c->tx_stuck_since || head != c->tx_stuck_head) {
        c->tx_stuck_since = now;
        c->tx_stuck_head = head;
        return;
    }
    if (now - c->tx_stuck_since < 1000000000ull)
        return;
    c->tx_resets++;
    kprintf("rainyday: %s: the card's send side hung (head %u tail %u, ours %u; status %#x tctl %#x txdctl %#x tarc %#x %#x): reset %u\n",
            c->dev->name, head, rd(c, TDT), c->tx_tail, rd(c, STATUS), rd(c, TCTL),
            c->pch ? rd(c, TXDCTL0) : 0, c->pch ? rd(c, TARC0) : 0, c->pch ? rd(c, TARC1) : 0, c->tx_resets);
    wr(c, IMC, 0xFFFFFFFFu);
    hw_setup(c, 0);
    c->dev->nocarrier = !(rd(c, STATUS) & STATUS_LU);
    wr(c, IMS, INT_RXT0 | INT_RXO | INT_RXDMT0 | INT_LSC | INT_TXDW);
    rd(c, ICR);
}

static int e1000_send(struct netdev *dev, const void *frame, size_t len)
{
    struct card *c = dev->priv;
    if (len > BUFSZ)
        return -1;
    struct tx_desc *d = &c->tx[c->tx_tail];
    if (d->cmd && !(d->status & DD)) {  /* the ring is full */
        tx_stuck(c);
        return -1;
    }
    c->tx_stuck_since = 0;
    memcpy(txb(c, c->tx_tail), frame, len);
    d->addr = to_le64(dma_addr(txb(c, c->tx_tail)));
    d->length = to_le16((uint16_t)len);
    d->cso = d->css = 0;
    d->special = 0;
    d->status = 0;
    d->cmd = TX_EOP | TX_IFCS | TX_RS;
    dma_wmb();
    c->tx_tail = (c->tx_tail + 1) % NTX;
    wr(c, TDT, c->tx_tail);
    dev->tx_packets++;
    dev->tx_bytes += len;
    return 0;
}

static uint32_t mac0(struct card *c)
{
    return c->mac[0] | c->mac[1] << 8 | c->mac[2] << 16 | (uint32_t)c->mac[3] << 24;
}

/* PCH: as Linux's e1000_initialize_hw_bits_ich8lan (the MAC's reserved
   bits the datasheet asks for: both send queues' descriptor control, the
   send arbitration, NFS filtering off; ECC on from Lynx Point) */
static void pch_hw_bits(struct card *c)
{
    wr(c, CTRL_EXT, rd(c, CTRL_EXT) | 1u << 22);
    wr(c, TXDCTL0, rd(c, TXDCTL0) | 1u << 22);
    wr(c, TXDCTL1, rd(c, TXDCTL1) | 1u << 22);
    wr(c, TARC0, rd(c, TARC0) | 1u << 23 | 1u << 24 | 1u << 26 | 1u << 27);
    uint32_t t1 = rd(c, TARC1) | 1u << 24 | 1u << 26 | 1u << 30;
    t1 = rd(c, TCTL) & TCTL_MULR ? t1 & ~(1u << 28) : t1 | 1u << 28;
    wr(c, TARC1, t1);
    wr(c, RFCTL, rd(c, RFCTL) | 0x40 | 0x80);
    if (c->lpt) {
        wr(c, PBECCSTS, rd(c, PBECCSTS) | 1u << 16);
        wr(c, CTRL, rd(c, CTRL) | CTRL_MEHE);
    }
}

/* PCH: the PHY (and the MAC-PHY interface) ours, not the management
   engine's, for a moment; 0: had */
static int swflag_take(struct card *c)
{
    wr(c, EXTCNF_CTRL, rd(c, EXTCNF_CTRL) | SWFLAG);
    for (int i = 0; i < 1000 && !(rd(c, EXTCNF_CTRL) & SWFLAG); i++) {
        delay_us(1000);
        wr(c, EXTCNF_CTRL, rd(c, EXTCNF_CTRL) | SWFLAG);
    }
    return rd(c, EXTCNF_CTRL) & SWFLAG ? 0 : -1;
}

static void swflag_give(struct card *c)
{
    wr(c, EXTCNF_CTRL, rd(c, EXTCNF_CTRL) & ~SWFLAG);
}

static uint16_t kmrn_read(struct card *c, int off)
{
    wr(c, KMRNCTRLSTA, ((uint32_t)off << 16 & 0x1F0000u) | 1u << 21);
    rd(c, STATUS);
    delay_us(2);
    return (uint16_t)rd(c, KMRNCTRLSTA);
}

static void kmrn_write(struct card *c, int off, uint16_t v)
{
    wr(c, KMRNCTRLSTA, ((uint32_t)off << 16 & 0x1F0000u) | v);
    rd(c, STATUS);
    delay_us(2);
}

/* the I218 on Lynx and Wildcat Point-LP hangs its send side at a gigabit
   unless the PLL clock is requested (Linux's e1000_k1_workaround_lpt_lp,
   "Work-around I218 hang issue"): at each link change, at 1000 Mb/s K1
   off, FEXTNVM6's PLL request on, K1 back; else the request off */
static void i218_k1_workaround(struct card *c)
{
    if (!c->i218_k1)
        return;
    uint32_t st = rd(c, STATUS);
    uint32_t f6 = rd(c, FEXTNVM6);
    if ((st & STATUS_LU) && (st & STATUS_SPEED_1000)) {
        if (swflag_take(c) < 0) {
            kprintf("rainyday: e1000e: the PHY semaphore stayed the firmware's (K1 workaround not done)\n");
            return;
        }
        uint16_t k1 = kmrn_read(c, KMRN_K1_CONFIG);
        kmrn_write(c, KMRN_K1_CONFIG, k1 & ~KMRN_K1_ENABLE);
        delay_us(20);
        wr(c, FEXTNVM6, f6 | 0x100);
        kmrn_write(c, KMRN_K1_CONFIG, k1);
        swflag_give(c);
    } else
        wr(c, FEXTNVM6, f6 & ~0x100u);
}

/* the card reset and set up: the link, its address, the rings (empty);
   at boot (first) and again after a suspend to RAM */
static int hw_setup(struct card *c, int first)
{
    wr(c, IMC, 0xFFFFFFFFu);
    if (c->pch) {                       /* the PHY ours, not the management engine's, for the reset */
        wr(c, EXTCNF_CTRL, rd(c, EXTCNF_CTRL) | SWFLAG);
        for (int i = 0; i < 1000 && !(rd(c, EXTCNF_CTRL) & SWFLAG); i++) {
            delay_us(1000);
            wr(c, EXTCNF_CTRL, rd(c, EXTCNF_CTRL) | SWFLAG);
        }
        if (!(rd(c, EXTCNF_CTRL) & SWFLAG))
            kprintf("rainyday: e1000e: the PHY semaphore stayed the firmware's\n");
    }
    wr(c, CTRL, rd(c, CTRL) | CTRL_RST);
    delay_us(c->pch ? 20000 : 2000);
    for (int i = 0; i < 1000 && (rd(c, CTRL) & CTRL_RST); i++)
        delay_us(10);
    if (c->pch) {
        for (int i = 0; i < 1500 && !(rd(c, STATUS) & STATUS_LAN_INIT_DONE); i++)
            delay_us(100);
        wr(c, STATUS, rd(c, STATUS) & ~STATUS_LAN_INIT_DONE);
        wr(c, EXTCNF_CTRL, rd(c, EXTCNF_CTRL) & ~SWFLAG);
    }
    wr(c, IMC, 0xFFFFFFFFu);
    rd(c, ICR);
    /* the link: up, speed found by itself (clear LRST, PHY reset, ILOS, VME) */
    wr(c, CTRL, (rd(c, CTRL) | CTRL_SLU | CTRL_ASDE) & ~((1u << 3) | (1u << 31) | (1u << 7) | (1u << 30)));

    /* the address: in RAR0 if loaded there (Address Valid), else the
       EEPROM; after a suspend, the one found at boot, written back */
    if (!first) {
        wr(c, RAL0, mac0(c));
        wr(c, RAH0, c->mac[4] | c->mac[5] << 8 | (1u << 31));
    } else {
        uint8_t *mac = c->mac;
        uint32_t ral = rd(c, RAL0), rah = rd(c, RAH0);
        if (rah & (1u << 31)) {
            for (int i = 0; i < 4; i++)
                mac[i] = (uint8_t)(ral >> (8 * i));
            mac[4] = (uint8_t)rah;
            mac[5] = (uint8_t)(rah >> 8);
        } else {
            if (c->pch)
                return -1;              /* (its NVM is not read by EERD: no address, no card) */
            for (int i = 0; i < 3; i++) {
                uint16_t w;
                if (eeprom(c, i, &w) < 0)
                    return -1;
                mac[2 * i] = (uint8_t)w;
                mac[2 * i + 1] = (uint8_t)(w >> 8);
            }
            wr(c, RAL0, mac0(c));
            wr(c, RAH0, mac[4] | mac[5] << 8 | (1u << 31));
        }
    }
    for (int i = 0; i < 128; i++)
        wr(c, MTA + 4 * i, 0);
    /* igb: the link only comes up once autonegotiation is (re)started in
       the PHY (BMCR: autonegotiation on, restart) */
    if (c->igb)
        phy_write(c, 0, 0x1000 | 0x0200 | 0x0100 | 0x0040);

    memset(c->rx, 0, sizeof c->rx);
    for (int i = 0; i < NRX; i++)
        c->rx[i].addr = to_le64(dma_addr(rxb(c, (unsigned)i)));
    uint64_t pa = dma_addr(c->rx);
    wr(c, RDBAL, (uint32_t)pa);
    wr(c, RDBAH, (uint32_t)(pa >> 32));
    wr(c, RDLEN, sizeof c->rx);
    wr(c, RDH, 0);
    if (c->igb) {                       /* 2 KiB buffers, advanced one-buffer descriptors; the queue on */
        wr(c, SRRCTL, 2 | 1u << 25);
        queue_on(c, RXDCTL);
    }
    wr(c, RDT, NRX - 1);
    c->rx_next = 0;
    wr(c, RCTL, RCTL_EN | RCTL_BAM | RCTL_MPE | RCTL_SECRC);      /* (buffers of 2048: size code 0) */

    memset(c->tx, 0, sizeof c->tx);
    pa = dma_addr(c->tx);
    wr(c, TDBAL, (uint32_t)pa);
    wr(c, TDBAH, (uint32_t)(pa >> 32));
    wr(c, TDLEN, sizeof c->tx);
    wr(c, TDH, 0);
    wr(c, TDT, 0);
    if (c->igb)
        queue_on(c, TXDCTL);
    if (c->igb || c->pch)
        wr(c, CTRL_EXT, rd(c, CTRL_EXT) | DRV_LOAD);
    c->tx_tail = 0;
    c->tx_stuck_since = 0;
    if (c->pch)
        pch_hw_bits(c);
    wr(c, TCTL, TCTL_EN | TCTL_PSP | 0x10u << 4 | 0x40u << 12);    /* collision threshold, distance */
    wr(c, TIPG, 10 | 8u << 10 | 6u << 20);                         /* the gaps, for copper */
    i218_k1_workaround(c);              /* (a link already up: no change to be told of) */
    return 0;
}

static int card(struct card *c, struct pci_dev *d)
{
    uint32_t bar0 = pci_bar(d, 0);
    if (bar0 & 1)
        return -1;
    uint64_t base = pci_bar_addr(d, 0);
    if (!base)
        return -1;
    if (!c->regs || c->regs_pa != base) {       /* (its 128 KiB of registers; ioremap's are never given back) */
        if (!(c->regs = ioremap(base, 0x20000)))
            return -1;
        c->regs_pa = base;
    }
    if (!c->rxbuf) {                    /* (2 buffers a page) */
        uint64_t rpa = frames_alloc_contig(NRX * BUFSZ / 4096, 4096);
        uint64_t tpa = rpa ? frames_alloc_contig(NTX * BUFSZ / 4096, 4096) : 0;
        if (!tpa)
            return -1;                  /* (a failed card's pages stay for the next to try) */
        c->rxbuf = P2V(rpa);
        c->txbuf = P2V(tpa);
    }
    c->pch = is_pch(d->device);
    c->lpt = is_lpt(d->device);
    c->i218_k1 = d->device == 0x155A || d->device == 0x1559 || d->device == 0x15A2 || d->device == 0x15A3;
    c->e1000e = d->device == 0x10D3 || c->pch;
    c->igb = is_igb(d->device);
    pci_enable_mem_and_dma(d);

    if (hw_setup(c, 1) < 0)
        return -1;

    if (!(c->dev = netdev_new("eth")))
        return -1;
    ksnprintf(c->dev->slot, sizeof c->dev->slot, "0000:%02x:%02x.%x", d->bus, d->dev, d->fn);
    memcpy(c->dev->mac, c->mac, 6);
    c->dev->send = e1000_send;
    c->dev->priv = c;
    if (c->irq_set && (c->pci.bus != d->bus || c->pci.dev != d->dev || c->pci.fn != d->fn))
        c->irq_set = 0;                 /* (a line registered for a card elsewhere: this one's too) */
    if (!c->irq_set) {
        pci_irq_vec(d, irqs[c - cards], &c->vec);
        c->irq_set = 1;
    }
    int msi = c->vec >= 0;
    c->dev->nocarrier = !(rd(c, STATUS) & STATUS_LU);
    wr(c, IMS, INT_RXT0 | INT_RXO | INT_RXDMT0 | INT_LSC | INT_TXDW);
    rd(c, ICR);
    kprintf("rainyday: %s: %s at %d:%d.%d (%s), mac %02x:%02x:%02x:%02x:%02x:%02x, link %s\n", c->dev->name,
            c->igb ? "igb" : c->pch ? "e1000e (PCH)" : c->e1000e ? "e1000e" : "e1000", d->bus, d->dev, d->fn,
            msi ? "MSI" : "its interrupt line", c->mac[0], c->mac[1], c->mac[2], c->mac[3], c->mac[4], c->mac[5],
            rd(c, STATUS) & STATUS_LU ? "up" : "down");
    c->pci = *d;
    __atomic_store_n(&c->live, 1, __ATOMIC_SEQ_CST);
    return 0;
}

/* suspend to RAM: no more interrupts, nothing received or sent (DMA off) */
static void card_suspend(void *arg)
{
    struct card *c = arg;
    wr(c, IMC, 0xFFFFFFFFu);
    wr(c, RCTL, 0);
    wr(c, TCTL, 0);
    rd(c, STATUS);
}

/* after the wake (its configuration space, MSI among it, back already) */
static void card_resume(void *arg)
{
    struct card *c = arg;
    pci_enable_mem_and_dma(&c->pci);
    hw_setup(c, 0);
    c->dev->nocarrier = !(rd(c, STATUS) & STATUS_LU);
    wr(c, IMS, INT_RXT0 | INT_RXO | INT_RXDMT0 | INT_LSC | INT_TXDW);
    rd(c, ICR);
}

/* let go (an eject, sysfs's unbind): no more interrupts, DMA off, its
   handler waited out, the interface gone (its addresses and routes with
   it); the card's slot free for the next */
static int card_release(void *arg)
{
    struct card *c = arg;
    card_suspend(c);
    pci_write32(&c->pci, 0x04, pci_read32(&c->pci, 0x04) & 0xFFF9u);   /* no memory decoding, no DMA */
    __atomic_store_n(&c->live, 0, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&c->in_irq, __ATOMIC_SEQ_CST))
        cpu_relax();
    if (c->vec >= 0) {
        pci_irq_off(&c->pci, c->vec);
        c->vec = -1;
        c->irq_set = 0;
    }
    kprintf("rainyday: %s: let go (%d:%d.%d)\n", c->dev->name, c->pci.bus, c->pci.dev, c->pci.fn);
    sysfs_net_remove(c->dev);
    netdev_free(c->dev);
    c->dev = 0;
    return 0;
}

static int is_model(uint16_t id)
{
    for (unsigned i = 0; i < sizeof models / sizeof models[0]; i++)
        if (models[i] == id)
            return 1;
    return 0;
}

static int take(const struct pci_dev *dp)
{
    struct pci_dev d = *dp;
    int k = 0;
    while (k < ncards && cards[k].live)
        k++;                            /* (a slot let go, else a new one) */
    if (k == NCARD || card(&cards[k], &d) < 0)
        return -1;
    pci_claim(&d, "e1000");
    pci_set_pm(&d, card_suspend, card_resume, &cards[k]);
    pci_set_release(&d, card_release, &cards[k]);
    if (k == ncards)
        ncards++;
    return 0;
}

/* a card hot-added: taken as at boot, its interface told (sysfs, uevent) */
static int hot_probe(const struct pci_dev *d)
{
    if (d->vendor != INTEL || !is_model(d->device) || take(d) < 0)
        return -1;
    for (int k = 0; k < ncards; k++)
        if (cards[k].live && cards[k].pci.bus == d->bus && cards[k].pci.dev == d->dev && cards[k].pci.fn == d->fn)
            sysfs_net_add(cards[k].dev);
    return 0;
}

/* every such card, up to NCARD: each an interface; how many */
int e1000_init(void)
{
    struct pci_dev d;
    for (int k = 0; k < NCARD; k++)
        cards[k].vec = -1;
    for (unsigned i = 0; i < sizeof models / sizeof models[0]; i++)
        for (int k = 0; ncards < NCARD && pci_find_nth(INTEL, models[i], k, &d) == 0; k++)
            take(&d);
    pci_hot_driver(hot_probe);
    return ncards ? ncards : -1;
}

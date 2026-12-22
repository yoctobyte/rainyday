/* Rainyday Xtensa (ESP32-S3): the OpenCores 10/100 Ethernet MAC that
   Espressif's QEMU puts where the ESP32's EMAC was (ticket 0068): QEMU
   only, the S3 itself has no Ethernet. Found by its mode register's reset
   value (0xA000); its interrupt is source 0 (the Wi-Fi MAC's, which QEMU
   lends it). Registers and descriptors as ESP-IDF's openeth driver has
   them (esp_eth/src/openeth): 128 descriptors of 8 bytes at +0x400, the
   first TX_BD_NUM for sending; a descriptor's first word is its flags
   (the low half) and length (the high half), the second the buffer's
   address, which the MAC reads and writes itself: buffers in internal
   SRAM (PSRAM is behind the cache, not where a bus master looks). */
#include <stdint.h>
#include "asm/io.h"
#include "asm/irq.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "../../kmalloc.h"
#include "../../mm.h"
#include "../../net/net.h"

#define OE              0x600CD000u
#define MODER           (OE + 0x00)
#define INT_SOURCE      (OE + 0x04)
#define INT_MASK        (OE + 0x08)
#define PACKETLEN       (OE + 0x18)
#define TX_BD_NUM       (OE + 0x20)
#define MIISTATUS       (OE + 0x3C)
#define MAC_ADDR0       (OE + 0x40)
#define MAC_ADDR1       (OE + 0x44)
#define DESC            (OE + 0x400)

#define MODER_DEFAULT   0xA000u
#define MODER_RST       (1u << 11)
#define MODER_PRO       (1u << 5)
#define MODER_TXEN      (1u << 1)
#define MODER_RXEN      (1u << 0)
#define INT_BUSY        (1u << 4)
#define INT_RXB         (1u << 2)
#define INT_TXB         (1u << 0)
#define LINKFAIL        (1u << 0)

#define TX_RD           (1u << 15)      /* the MAC's until sent */
#define TX_WR           (1u << 13)      /* the last: wraps */
#define RX_E            (1u << 15)      /* empty: the MAC's until filled */
#define RX_IRQ          (1u << 14)
#define RX_WR           (1u << 13)

#define ETH_SOURCE      0               /* (ETS_ETH_MAC_INTR_SOURCE, in QEMU) */
#define NTX             2
#define NRX             6
#define BUFSZ           1600

static struct netdev *dev;
static uint8_t *txbuf[NTX], *rxbuf[NRX];
static int tx_next, rx_next;

static uint32_t desc(int i, int w) { return readl(REG(DESC + 8u * (uint32_t)i + 4u * (uint32_t)w)); }
static void set_desc(int i, int w, uint32_t v) { writel(v, REG(DESC + 8u * (uint32_t)i + 4u * (uint32_t)w)); }

static int in_sram(const void *p)
{
    uintptr_t a = (uintptr_t)p;
    return a >= 0x3FC88000u && a + BUFSZ <= 0x3FD00000u;
}

static int oe_send(struct netdev *d, const void *frame, size_t len)
{
    if (len > BUFSZ || (desc(tx_next, 0) & TX_RD)) {
        d->tx_dropped++;
        return -1;                      /* (still sending the last one there) */
    }
    memcpy(txbuf[tx_next], frame, len);
    set_desc(tx_next, 1, (uint32_t)(uintptr_t)txbuf[tx_next]);
    set_desc(tx_next, 0, (uint32_t)len << 16 | TX_RD | (tx_next == NTX - 1 ? TX_WR : 0));   /* (sends now) */
    tx_next = (tx_next + 1) % NTX;
    d->tx_packets++;
    d->tx_bytes += len;
    return 0;
}

static void rx_arm(int i)
{
    set_desc(NTX + i, 1, (uint32_t)(uintptr_t)rxbuf[i]);
    set_desc(NTX + i, 0, RX_E | RX_IRQ | (i == NRX - 1 ? RX_WR : 0));
}

/* the frames the MAC has filled, in ring order; a ring's worth at most */
static void oe_irq(void)
{
    uint32_t why = readl(REG(INT_SOURCE));
    writel(why, REG(INT_SOURCE));       /* (write one to clear) */
    for (int budget = NRX; budget > 0; budget--) {
        uint32_t w = desc(NTX + rx_next, 0);
        if (w & RX_E)
            break;
        uint32_t len = w >> 16;
        if (len && len <= BUFSZ && !(w & 0x7F))   /* (no error flags) */
            net_rx(dev, rxbuf[rx_next], len);
        else
            dev->rx_dropped++;
        rx_arm(rx_next);
        rx_next = (rx_next + 1) % NRX;
    }
    dev->nocarrier = (readl(REG(MIISTATUS)) & LINKFAIL) != 0;
}

void openeth_init(void)
{
    if (readl(REG(MODER)) != MODER_DEFAULT || readl(REG(INT_MASK)) != 0)
        return;                         /* (not QEMU's MAC: nothing there) */
    /* the DMA buffers in SRAM, which the MAC reaches (kmalloc may give
       PSRAM), two to a frame */
    uint8_t *page = 0;
    for (int i = 0; i < NTX + NRX; i++) {
        if (!(i & 1)) {
            uint64_t pa = frames_alloc_contig(1, PAGE_SIZE);    /* (the allocator's own frames: SRAM;
                                                                   frame_alloc may give PSRAM first) */
            page = pa ? (uint8_t *)P2V(pa) : 0;
        }
        uint8_t *b = page ? page + (i & 1) * BUFSZ : 0;
        if (!b || !in_sram(b)) {
            kprintf("rainyday: openeth: no buffer in SRAM\n");
            return;                     /* (what was taken stays: a few KiB, once) */
        }
        if (i < NTX)
            txbuf[i] = b;
        else
            rxbuf[i - NTX] = b;
    }
    if (!(dev = netdev_new("eth")))
        return;
    writel(MODER_DEFAULT | MODER_RST, REG(MODER));
    writel(MODER_DEFAULT, REG(MODER));
    uint32_t m0 = readl(REG(MAC_ADDR0)), m1 = readl(REG(MAC_ADDR1));
    if (!m0 && !m1) {                   /* (none set: QEMU's default) */
        m0 = 0x00123456u;
        m1 = 0x5254u;
        writel(m0, REG(MAC_ADDR0));
        writel(m1, REG(MAC_ADDR1));
    }
    const uint8_t mac[6] = { (uint8_t)(m1 >> 8), (uint8_t)m1, (uint8_t)(m0 >> 24), (uint8_t)(m0 >> 16),
                             (uint8_t)(m0 >> 8), (uint8_t)m0 };
    memcpy(dev->mac, mac, 6);
    writel(64u << 16 | BUFSZ, REG(PACKETLEN));
    writel(NTX, REG(TX_BD_NUM));
    for (int i = 0; i < NTX; i++) {
        set_desc(i, 1, (uint32_t)(uintptr_t)txbuf[i]);
        set_desc(i, 0, i == NTX - 1 ? TX_WR : 0);
    }
    for (int i = 0; i < NRX; i++)
        rx_arm(i);
    dev->send = oe_send;
    dev->nocarrier = (readl(REG(MIISTATUS)) & LINKFAIL) != 0;
    irq_register(ETH_SOURCE, oe_irq);
    writel(INT_RXB | INT_BUSY, REG(INT_MASK));
    writel(MODER_DEFAULT | MODER_PRO | MODER_TXEN | MODER_RXEN, REG(MODER));
    kprintf("rainyday: %s: openeth %02x:%02x:%02x:%02x:%02x:%02x\n", dev->name, mac[0], mac[1], mac[2], mac[3],
            mac[4], mac[5]);
}

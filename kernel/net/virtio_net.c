/* Gibux: virtio-net, the legacy (0.9.5) PCI interface QEMU's
   virtio-net-pci still offers: registers in I/O space (BAR 0), split
   virtqueues at a page frame number. Queue 0 receives, queue 1 sends. The
   rings and the buffers live in the kernel image, which is physically
   contiguous. */
#include <stdint.h>
#include "net.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../arch/x86_64/io.h"
#include "../arch/x86_64/pci.h"
#include "../arch/x86_64/irq.h"
#include "../arch/x86_64/layout.h"

#define VIRTIO_VENDOR      0x1AF4
#define VIRTIO_NET_LEGACY  0x1000

#define REG_HOST_FEATURES  0x00
#define REG_GUEST_FEATURES 0x04
#define REG_QUEUE_PFN      0x08
#define REG_QUEUE_SIZE     0x0C
#define REG_QUEUE_SELECT   0x0E
#define REG_QUEUE_NOTIFY   0x10
#define REG_STATUS         0x12
#define REG_ISR            0x13
#define REG_MAC            0x14

#define STATUS_ACK         1
#define STATUS_DRIVER      2
#define STATUS_DRIVER_OK   4

#define F_MAC              (1u << 5)
#define F_ANY_LAYOUT       (1u << 27)

#define QMAX 256
#define BUFSZ 2048
#define HDRLEN 10                       /* struct virtio_net_hdr, no mergeable buffers */

struct vq_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags, next;
};
#define DESC_WRITE 2

struct vq {
    uint16_t size;
    struct vq_desc *desc;
    volatile uint16_t *avail;           /* flags, idx, ring[size] */
    volatile uint8_t *used;             /* flags, idx, ring[size] of {u32 id, u32 len} */
    uint16_t last_used;
    uint16_t free_head, nfree;
};

/* each queue: the descriptor table and the available ring in the first two
   pages (with QMAX 256: 4096 + 518 bytes), the used ring from the next page
   boundary */
static uint8_t qmem[2][3 * 4096] __attribute__((aligned(4096)));
static uint8_t rxbuf[QMAX][BUFSZ] __attribute__((aligned(16)));
static uint8_t txbuf[QMAX][BUFSZ] __attribute__((aligned(16)));
static struct vq rxq, txq;
static uint16_t iobase;

static uint64_t image_phys(const void *p)
{
    return (uint64_t)p - KERNEL_VMA;
}

static inline void outw(uint16_t port, uint16_t v)
{
    __asm__ volatile ("outw %0, %1" : : "a"(v), "Nd"(port));
}

static inline uint16_t inw(uint16_t port)
{
    uint16_t v;
    __asm__ volatile ("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static inline void outl32(uint16_t port, uint32_t v)
{
    __asm__ volatile ("outl %0, %1" : : "a"(v), "Nd"(port));
}

static inline uint32_t inl32(uint16_t port)
{
    uint32_t v;
    __asm__ volatile ("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static inline void barrier(void)
{
    __asm__ volatile ("" : : : "memory");
}

static int vq_setup(int index, struct vq *q, uint8_t *mem)
{
    outw(iobase + REG_QUEUE_SELECT, (uint16_t)index);
    uint16_t size = inw(iobase + REG_QUEUE_SIZE);
    if (size == 0 || size > QMAX)
        return -1;
    memset(mem, 0, 3 * 4096);
    q->size = size;
    q->desc = (struct vq_desc *)mem;
    q->avail = (volatile uint16_t *)(mem + 16 * size);
    uint64_t used_off = (16 * size + 6 + 2 * size + 4095) & ~4095UL;
    q->used = mem + used_off;
    q->last_used = 0;
    outl32(iobase + REG_QUEUE_PFN, (uint32_t)(image_phys(mem) >> 12));
    return 0;
}

static void rx_post(uint16_t id)
{
    rxq.desc[id].addr = image_phys(rxbuf[id]);
    rxq.desc[id].len = BUFSZ;
    rxq.desc[id].flags = DESC_WRITE;
    uint16_t idx = rxq.avail[1];
    rxq.avail[2 + idx % rxq.size] = id;
    barrier();
    rxq.avail[1] = (uint16_t)(idx + 1);
}

/* sent frames: their descriptors are free again */
static void tx_reclaim(void)
{
    for (;;) {
        uint16_t used_idx = *(volatile uint16_t *)(txq.used + 2);
        if (txq.last_used == used_idx)
            break;
        txq.last_used++;
        txq.nfree++;
    }
}

static void net_irq(void)
{
    inb(iobase + REG_ISR);              /* reading acknowledges */
    /* received frames */
    int posted = 0;
    for (;;) {
        uint16_t used_idx = *(volatile uint16_t *)(rxq.used + 2);
        if (rxq.last_used == used_idx)
            break;
        volatile uint32_t *e = (volatile uint32_t *)(rxq.used + 4 + 8 * (rxq.last_used % rxq.size));
        uint16_t id = (uint16_t)e[0];
        uint32_t len = e[1];
        rxq.last_used++;
        if (len > HDRLEN && id < rxq.size) {
            netif.rx_packets++;
            netif.rx_bytes += len - HDRLEN;
            net_rx(rxbuf[id] + HDRLEN, len - HDRLEN);
        }
        rx_post(id);
        posted = 1;
    }
    if (posted)
        outw(iobase + REG_QUEUE_NOTIFY, 0);
    tx_reclaim();
}

int netdev_send(const void *frame, size_t len)
{
    if (!iobase || len > BUFSZ - HDRLEN)
        return -1;
    if (txq.nfree == 0)
        tx_reclaim();
    if (txq.nfree == 0)
        return -1;
    uint16_t id = txq.free_head;
    txq.free_head = (uint16_t)((txq.free_head + 1) % txq.size);
    txq.nfree--;
    memset(txbuf[id], 0, HDRLEN);
    memcpy(txbuf[id] + HDRLEN, frame, len);
    txq.desc[id].addr = image_phys(txbuf[id]);
    txq.desc[id].len = (uint32_t)(len + HDRLEN);
    txq.desc[id].flags = 0;
    uint16_t idx = txq.avail[1];
    txq.avail[2 + idx % txq.size] = id;
    barrier();
    txq.avail[1] = (uint16_t)(idx + 1);
    barrier();
    outw(iobase + REG_QUEUE_NOTIFY, 1);
    netif.tx_packets++;
    netif.tx_bytes += len;
    return 0;
}

int virtio_net_init(void)
{
    struct pci_dev d;
    if (pci_find(VIRTIO_VENDOR, VIRTIO_NET_LEGACY, &d) < 0)
        return -1;
    uint32_t bar0 = pci_bar(&d, 0);
    if (!(bar0 & 1)) {
        kprintf("virtio-net: BAR 0 is not I/O space (a modern-only device?)\n");
        return -1;
    }
    iobase = (uint16_t)(bar0 & ~3u);
    pci_enable_io_and_dma(&d);

    outb(iobase + REG_STATUS, 0);       /* reset */
    outb(iobase + REG_STATUS, STATUS_ACK);
    outb(iobase + REG_STATUS, STATUS_ACK | STATUS_DRIVER);
    uint32_t features = inl32(iobase + REG_HOST_FEATURES);
    outl32(iobase + REG_GUEST_FEATURES, features & (F_MAC | F_ANY_LAYOUT));
    if (vq_setup(0, &rxq, qmem[0]) < 0 || vq_setup(1, &txq, qmem[1]) < 0) {
        kprintf("virtio-net: bad queue size\n");
        iobase = 0;
        return -1;
    }
    txq.free_head = 0;
    txq.nfree = txq.size;
    for (int i = 0; i < 6; i++)
        netif.mac[i] = inb(iobase + REG_MAC + i);
    for (uint16_t i = 0; i < rxq.size; i++)
        rx_post(i);
    irq_register(d.irq, net_irq);
    outb(iobase + REG_STATUS, STATUS_ACK | STATUS_DRIVER | STATUS_DRIVER_OK);
    outw(iobase + REG_QUEUE_NOTIFY, 0);
    kprintf("gibux: virtio-net at %d:%d.%d irq %d, mac %02x:%02x:%02x:%02x:%02x:%02x\n",
            d.bus, d.dev, d.fn, d.irq, netif.mac[0], netif.mac[1], netif.mac[2],
            netif.mac[3], netif.mac[4], netif.mac[5]);
    return 0;
}

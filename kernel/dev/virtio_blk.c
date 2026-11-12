/* Gibux: virtio-blk through the legacy PCI interface, like virtio-net:
   registers in I/O space, one split virtqueue at a page frame number. One
   request at a time: a header, the data (through a bounce buffer in the
   kernel image, which is physically contiguous) and a status byte. The
   caller sleeps until the interrupt; before the first process runs (also
   while the kernel loads it) it polls. */
#include <stdint.h>
#include "blk.h"
#include "../proc.h"
#include "../errno.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../arch/x86_64/io.h"
#include "../arch/x86_64/pci.h"
#include "../arch/x86_64/irq.h"
#include "../arch/x86_64/layout.h"

#define VIRTIO_VENDOR      0x1AF4
#define VIRTIO_BLK_LEGACY  0x1001

#define REG_HOST_FEATURES  0x00
#define REG_GUEST_FEATURES 0x04
#define REG_QUEUE_PFN      0x08
#define REG_QUEUE_SIZE     0x0C
#define REG_QUEUE_SELECT   0x0E
#define REG_QUEUE_NOTIFY   0x10
#define REG_STATUS         0x12
#define REG_ISR            0x13
#define REG_CAPACITY       0x14         /* device config: 64-bit sector count */

#define STATUS_ACK         1
#define STATUS_DRIVER      2
#define STATUS_DRIVER_OK   4

#define F_RO               (1u << 5)

#define T_IN  0
#define T_OUT 1

#define DESC_NEXT  1
#define DESC_WRITE 2

#define QMAX 256

struct vq_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags, next;
};

struct blk_req {
    uint32_t type, reserved;
    uint64_t sector;
};

static uint8_t qmem[3 * 4096] __attribute__((aligned(4096)));
static uint8_t bounce[BLK_MAX_SECTORS * 512] __attribute__((aligned(4096)));
static struct blk_req req __attribute__((aligned(16)));
static volatile uint8_t req_status;

static uint16_t iobase;
static uint16_t qsize, last_used;
static struct vq_desc *desc;
static volatile uint16_t *avail;
static volatile uint8_t *used;
static uint64_t capacity;
static int readonly, busy;
static int done_chan;

static uint64_t image_phys(const void *p)
{
    return (uint64_t)p - KERNEL_VMA;
}

static inline void barrier(void)
{
    __asm__ volatile ("" : : : "memory");
}

static uint16_t used_idx(void)
{
    return *(volatile uint16_t *)(used + 2);
}

static void blk_irq(void)
{
    inb(iobase + REG_ISR);
    wakeup(&done_chan);
}

int blk_present(void)
{
    return iobase != 0;
}

uint64_t blk_sectors(void)
{
    return capacity;
}

int blk_readonly(void)
{
    return readonly;
}

/* nsect sectors at sector, to or from buf (any kernel memory) */
int blk_rw(uint64_t sector, void *buf, uint32_t nsect, int write)
{
    if (!iobase)
        return -ENXIO;
    if (nsect == 0 || nsect > BLK_MAX_SECTORS || sector + nsect > capacity)
        return -EINVAL;
    if (write && readonly)
        return -EROFS;
    while (busy)
        sleep_nointr(&busy);
    busy = 1;
    req.type = write ? T_OUT : T_IN;
    req.reserved = 0;
    req.sector = sector;
    req_status = 0xFF;
    if (write)
        memcpy(bounce, buf, nsect * 512);
    desc[0].addr = image_phys(&req);
    desc[0].len = sizeof req;
    desc[0].flags = DESC_NEXT;
    desc[0].next = 1;
    desc[1].addr = image_phys(bounce);
    desc[1].len = nsect * 512;
    desc[1].flags = DESC_NEXT | (write ? 0 : DESC_WRITE);
    desc[1].next = 2;
    desc[2].addr = image_phys((const void *)&req_status);
    desc[2].len = 1;
    desc[2].flags = DESC_WRITE;
    desc[2].next = 0;
    uint16_t idx = avail[1];
    avail[2 + idx % qsize] = 0;
    barrier();
    avail[1] = (uint16_t)(idx + 1);
    barrier();
    outw(iobase + REG_QUEUE_NOTIFY, 0);
    while (used_idx() == last_used) {
        if (current && current->state == P_RUNNING)
            sleep_nointr(&done_chan);   /* the interrupt wakes us */
        else
            barrier();
    }
    last_used++;
    int r = req_status == 0 ? 0 : -EIO;
    if (r == 0 && !write)
        memcpy(buf, bounce, nsect * 512);
    busy = 0;
    wakeup(&busy);
    return r;
}

int blk_init(void)
{
    struct pci_dev d;
    if (pci_find(VIRTIO_VENDOR, VIRTIO_BLK_LEGACY, &d) < 0)
        return -1;
    uint32_t bar0 = pci_bar(&d, 0);
    if (!(bar0 & 1))
        return -1;
    iobase = (uint16_t)(bar0 & ~3u);
    pci_enable_io_and_dma(&d);
    outb(iobase + REG_STATUS, 0);
    outb(iobase + REG_STATUS, STATUS_ACK);
    outb(iobase + REG_STATUS, STATUS_ACK | STATUS_DRIVER);
    uint32_t features = inl(iobase + REG_HOST_FEATURES);
    readonly = (features & F_RO) != 0;
    outl(iobase + REG_GUEST_FEATURES, features & F_RO);
    outw(iobase + REG_QUEUE_SELECT, 0);
    qsize = inw(iobase + REG_QUEUE_SIZE);
    if (qsize < 3 || qsize > QMAX) {
        iobase = 0;
        return -1;
    }
    memset(qmem, 0, sizeof qmem);
    desc = (struct vq_desc *)qmem;
    avail = (volatile uint16_t *)(qmem + 16 * qsize);
    used = qmem + ((16 * qsize + 6 + 2 * qsize + 4095) & ~4095UL);
    outl(iobase + REG_QUEUE_PFN, (uint32_t)(image_phys(qmem) >> 12));
    capacity = (uint64_t)inl(iobase + REG_CAPACITY) | ((uint64_t)inl(iobase + REG_CAPACITY + 4) << 32);
    irq_register(d.irq, blk_irq);
    outb(iobase + REG_STATUS, STATUS_ACK | STATUS_DRIVER | STATUS_DRIVER_OK);
    kprintf("gibux: virtio-blk at %d:%d.%d irq %d, %lu MiB%s\n", d.bus, d.dev, d.fn, d.irq,
            capacity / 2048, readonly ? ", read-only" : "");
    return 0;
}

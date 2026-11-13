/* Gibux: virtio-blk through the legacy PCI interface, like virtio-net:
   registers in I/O space, one split virtqueue at a page frame number. One
   request at a time: a header, the data (through a bounce buffer in the
   kernel image, which is physically contiguous) and a status byte, per
   disk. The caller sleeps until the interrupt; before the first process runs (also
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
#include "../fs.h"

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

#define NVD 4                           /* disks: vda .. vdd */

/* one disk's queue, bounce buffer and request, in the kernel image (which
   is physically contiguous) */
struct vd {
    uint8_t qmem[3 * 4096] __attribute__((aligned(4096)));
    uint8_t bounce[BLK_MAX_SECTORS * 512] __attribute__((aligned(4096)));
    struct blk_req req __attribute__((aligned(16)));
    volatile uint8_t status;
    uint16_t iobase;
    uint16_t qsize, last_used;
    struct vq_desc *desc;
    volatile uint16_t *avail;
    volatile uint8_t *used;
    int busy, done_chan;
};

static struct vd vds[NVD] __attribute__((aligned(4096)));
static int nvd;

static uint64_t image_phys(const void *p)
{
    return (uint64_t)p - KERNEL_VMA;
}

static inline void barrier(void)
{
    __asm__ volatile ("" : : : "memory");
}

static uint16_t used_idx(struct vd *v)
{
    return *(volatile uint16_t *)(v->used + 2);
}

/* one line may be shared: every disk on it looks */
static void blk_irq(void)
{
    for (int i = 0; i < nvd; i++)
        if (inb(vds[i].iobase + REG_ISR) & 1)
            wakeup(&vds[i].done_chan);
}

/* nsect sectors at sector, to or from buf (any kernel memory) */
static int vd_rw(struct blkdev *d, uint64_t sector, void *buf, uint32_t nsect, int write)
{
    struct vd *v = d->priv;
    while (v->busy)
        sleep_nointr(&v->busy);
    v->busy = 1;
    v->req.type = write ? T_OUT : T_IN;
    v->req.reserved = 0;
    v->req.sector = sector;
    v->status = 0xFF;
    if (write)
        memcpy(v->bounce, buf, nsect * 512);
    struct vq_desc *desc = v->desc;
    desc[0].addr = image_phys(&v->req);
    desc[0].len = sizeof v->req;
    desc[0].flags = DESC_NEXT;
    desc[0].next = 1;
    desc[1].addr = image_phys(v->bounce);
    desc[1].len = nsect * 512;
    desc[1].flags = DESC_NEXT | (write ? 0 : DESC_WRITE);
    desc[1].next = 2;
    desc[2].addr = image_phys((const void *)&v->status);
    desc[2].len = 1;
    desc[2].flags = DESC_WRITE;
    desc[2].next = 0;
    uint16_t idx = v->avail[1];
    v->avail[2 + idx % v->qsize] = 0;
    barrier();
    v->avail[1] = (uint16_t)(idx + 1);
    barrier();
    outw(v->iobase + REG_QUEUE_NOTIFY, 0);
    while (used_idx(v) == v->last_used) {
        if (current && current->state == P_RUNNING)
            sleep_nointr(&v->done_chan);        /* the interrupt wakes us */
        else
            barrier();
    }
    v->last_used++;
    int r = v->status == 0 ? 0 : -EIO;
    if (r == 0 && !write)
        memcpy(buf, v->bounce, nsect * 512);
    v->busy = 0;
    wakeup(&v->busy);
    return r;
}

static int vd_init(struct vd *v, struct pci_dev *d, int n)
{
    uint32_t bar0 = pci_bar(d, 0);
    if (!(bar0 & 1))
        return -1;
    uint16_t io = (uint16_t)(bar0 & ~3u);
    pci_enable_io_and_dma(d);
    outb(io + REG_STATUS, 0);
    outb(io + REG_STATUS, STATUS_ACK);
    outb(io + REG_STATUS, STATUS_ACK | STATUS_DRIVER);
    uint32_t features = inl(io + REG_HOST_FEATURES);
    int ro = (features & F_RO) != 0;
    outl(io + REG_GUEST_FEATURES, features & F_RO);
    outw(io + REG_QUEUE_SELECT, 0);
    uint16_t qsize = inw(io + REG_QUEUE_SIZE);
    if (qsize < 3 || qsize > QMAX)
        return -1;
    memset(v->qmem, 0, sizeof v->qmem);
    v->iobase = io;
    v->qsize = qsize;
    v->desc = (struct vq_desc *)v->qmem;
    v->avail = (volatile uint16_t *)(v->qmem + 16 * qsize);
    v->used = v->qmem + ((16 * qsize + 6 + 2 * qsize + 4095) & ~4095UL);
    outl(io + REG_QUEUE_PFN, (uint32_t)(image_phys(v->qmem) >> 12));
    uint64_t capacity = (uint64_t)inl(io + REG_CAPACITY) | ((uint64_t)inl(io + REG_CAPACITY + 4) << 32);
    irq_register(d->irq, blk_irq);
    outb(io + REG_STATUS, STATUS_ACK | STATUS_DRIVER | STATUS_DRIVER_OK);
    char name[8];
    ksnprintf(name, sizeof name, "vd%c", 'a' + n);
    if (!blk_add(name, DEV(VD_MAJOR, n * VD_MINORS), capacity, ro, vd_rw, v))
        return -1;
    kprintf("gibux: virtio-blk %s at %d:%d.%d irq %d, %lu MiB%s\n", name, d->bus, d->dev, d->fn, d->irq,
            capacity / 2048, ro ? ", read-only" : "");
    return 0;
}

/* every virtio disk, in PCI order */
int virtio_blk_init(void)
{
    struct pci_dev d;
    for (int i = 0; nvd < NVD && pci_find_nth(VIRTIO_VENDOR, VIRTIO_BLK_LEGACY, i, &d) == 0; i++)
        if (vd_init(&vds[nvd], &d, nvd) == 0)
            nvd++;
    return nvd;
}

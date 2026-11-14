/* Gibux: the virtio PCI transport (dev/virtio.h), from the virtio
   specification (OASIS, version 1.2: 4.1, "Virtio Over PCI Bus", with its
   legacy interface sections for the old one). */
#include <stdint.h>
#include "virtio.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../arch/x86_64/io.h"
#include "../arch/x86_64/irq.h"
#include "../mm.h"

/* legacy registers (I/O space; the device's configuration follows at 0x14
   while MSI-X is off, which it stays here) */
#define L_HOST_FEATURES  0x00
#define L_GUEST_FEATURES 0x04
#define L_QUEUE_PFN      0x08
#define L_QUEUE_SIZE     0x0C
#define L_QUEUE_SELECT   0x0E
#define L_QUEUE_NOTIFY   0x10
#define L_STATUS         0x12
#define L_ISR            0x13
#define L_CONFIG         0x14

/* the modern common configuration structure */
#define C_DFSELECT     0x00
#define C_DF           0x04
#define C_GFSELECT     0x08
#define C_GF           0x0C
#define C_MSIX_CONFIG  0x10
#define C_STATUS       0x14
#define C_Q_SELECT     0x16
#define C_Q_SIZE       0x18
#define C_Q_MSIX       0x1A
#define C_Q_ENABLE     0x1C
#define C_Q_NOTIFY_OFF 0x1E
#define C_Q_DESC       0x20
#define C_Q_DRIVER     0x28
#define C_Q_DEVICE     0x30

#define S_ACK         1
#define S_DRIVER      2
#define S_DRIVER_OK   4
#define S_FEATURES_OK 8

#define NO_VECTOR 0xFFFF

static inline void barrier(void)
{
    __asm__ volatile ("" : : : "memory");
}

static uint8_t  c8(struct vio *v, int o)  { return *(volatile uint8_t *)(v->common + o); }
static uint16_t c16(struct vio *v, int o) { return *(volatile uint16_t *)(v->common + o); }
static uint32_t c32(struct vio *v, int o) { return *(volatile uint32_t *)(v->common + o); }
static void w8(struct vio *v, int o, uint8_t x)   { *(volatile uint8_t *)(v->common + o) = x; }
static void w16(struct vio *v, int o, uint16_t x) { *(volatile uint16_t *)(v->common + o) = x; }
static void w32(struct vio *v, int o, uint32_t x) { *(volatile uint32_t *)(v->common + o) = x; }
static void w64(struct vio *v, int o, uint64_t x)
{
    w32(v, o, (uint32_t)x);
    w32(v, o + 4, (uint32_t)(x >> 32));
}

static uint8_t status(struct vio *v)
{
    return v->io ? inb(v->io + L_STATUS) : c8(v, C_STATUS);
}

static void set_status(struct vio *v, uint8_t s)
{
    if (v->io)
        outb(v->io + L_STATUS, s);
    else
        w8(v, C_STATUS, s);
}

int vio_find(int type, int nth, struct pci_dev *out)
{
    /* transitional: net 0x1000, block 0x1001; modern: 0x1040 + type */
    uint16_t legacy = type == 1 ? 0x1000 : type == 2 ? 0x1001 : 0;
    int i = 0;
    if (legacy)
        for (; pci_find_nth(VIRTIO_VENDOR, legacy, i, out) == 0; i++)
            if (i == nth)
                return 0;
    return pci_find_nth(VIRTIO_VENDOR, (uint16_t)(0x1040 + type), nth - i, out);
}

/* a structure a vendor capability points at */
static volatile uint8_t *structure(const struct pci_dev *d, int cap, uint32_t minlen)
{
    uint32_t bar = pci_read32(d, (uint8_t)(cap + 4)) & 0xFF;
    uint32_t off = pci_read32(d, (uint8_t)(cap + 8));
    uint32_t len = pci_read32(d, (uint8_t)(cap + 12));
    if (bar > 5 || len < minlen)
        return 0;
    uint64_t base = pci_bar_addr(d, (int)bar);
    if (!base)
        return 0;
    return ioremap(base + off, len);
}

static int modern(struct vio *v, const struct pci_dev *d)
{
    if (!(pci_read32(d, 0x04) >> 16 & 0x10))
        return -1;
    int cap = pci_read32(d, 0x34) & 0xFC;
    for (int n = 0; cap && n < 48; n++) {
        uint32_t w0 = pci_read32(d, (uint8_t)cap);
        if ((w0 & 0xFF) == 0x09) {                     /* vendor specific: virtio's */
            int type = (int)(w0 >> 24);
            if (type == 1 && !v->common)
                v->common = structure(d, cap, 0x38);
            else if (type == 2 && !v->notify) {
                v->notify = structure(d, cap, 2);
                v->notify_mult = pci_read32(d, (uint8_t)(cap + 16));
            } else if (type == 3 && !v->isr)
                v->isr = structure(d, cap, 1);
            else if (type == 4 && !v->dev)
                v->dev = structure(d, cap, 1);
        }
        cap = (w0 >> 8) & 0xFC;
    }
    return v->common && v->notify && v->isr ? 0 : -1;
}

int vio_open(struct vio *v, const struct pci_dev *d)
{
    memset(v, 0, sizeof *v);
    v->pci = *d;
    uint32_t bar0 = pci_bar(d, 0);
    if (d->device < 0x1040 && (bar0 & 1)) {
        v->io = (uint16_t)(bar0 & ~3u);
        pci_enable_io_and_dma(d);
    } else {
        pci_enable_mem_and_dma(d);
        if (modern(v, d) < 0) {
            kprintf("virtio: %d:%d.%d: no structures to drive it by\n", d->bus, d->dev, d->fn);
            return -1;
        }
    }
    set_status(v, 0);                                  /* reset */
    if (!v->io)
        for (int i = 0; i < 100000 && c8(v, C_STATUS); i++)
            __asm__ volatile ("pause");
    set_status(v, S_ACK);
    set_status(v, S_ACK | S_DRIVER);
    return 0;
}

int64_t vio_negotiate(struct vio *v, uint64_t want)
{
    if (v->io) {
        uint32_t f = inl(v->io + L_HOST_FEATURES) & (uint32_t)want;
        outl(v->io + L_GUEST_FEATURES, f);
        return f;
    }
    w32(v, C_DFSELECT, 0);
    uint64_t f = c32(v, C_DF);
    w32(v, C_DFSELECT, 1);
    f |= (uint64_t)c32(v, C_DF) << 32;
    if (!(f & VIO_F_VERSION_1))
        return -1;
    f &= want | VIO_F_VERSION_1;
    w32(v, C_GFSELECT, 0);
    w32(v, C_GF, (uint32_t)f);
    w32(v, C_GFSELECT, 1);
    w32(v, C_GF, (uint32_t)(f >> 32));
    set_status(v, S_ACK | S_DRIVER | S_FEATURES_OK);
    if (!(status(v) & S_FEATURES_OK))
        return -1;
    return (int64_t)f;
}

int vio_queue(struct vio *v, int index, uint8_t *mem, uint16_t max, struct vq *q)
{
    uint16_t size;
    if (v->io) {
        outw(v->io + L_QUEUE_SELECT, (uint16_t)index);
        size = inw(v->io + L_QUEUE_SIZE);              /* (the legacy size is fixed) */
        if (size > max)
            return -1;
    } else {
        w16(v, C_Q_SELECT, (uint16_t)index);
        size = c16(v, C_Q_SIZE);
        if (size > max)
            size = max;
    }
    if (size == 0)
        return -1;
    memset(mem, 0, VQ_MEM);
    q->index = (uint16_t)index;
    q->size = size;
    q->last_used = 0;
    q->desc = (struct vq_desc *)mem;
    q->avail = (volatile uint16_t *)(mem + 16 * size);
    q->used = mem + ((16 * size + 6 + 2 * size + 4095) & ~4095UL);
    if (v->io) {
        outl(v->io + L_QUEUE_PFN, (uint32_t)(image_phys(mem) >> 12));
        return 0;
    }
    w16(v, C_Q_SIZE, size);
    w64(v, C_Q_DESC, image_phys(q->desc));
    w64(v, C_Q_DRIVER, image_phys((const void *)q->avail));
    w64(v, C_Q_DEVICE, image_phys((const void *)q->used));
    q->notify_off = c16(v, C_Q_NOTIFY_OFF);
    w16(v, C_Q_MSIX, v->msix ? 0 : NO_VECTOR);
    if (v->msix && c16(v, C_Q_MSIX) != 0)
        return -1;
    w16(v, C_Q_ENABLE, 1);
    return 0;
}

void vio_irq(struct vio *v, void (*fn)(void))
{
    if (!v->io && pci_msix(&v->pci, fn)) {
        v->msix = 1;
        w16(v, C_MSIX_CONFIG, NO_VECTOR);              /* (configuration changes: not wanted) */
        return;
    }
    irq_register(v->pci.irq, fn);
}

void vio_ready(struct vio *v)
{
    set_status(v, (uint8_t)(S_ACK | S_DRIVER | S_DRIVER_OK | (v->io ? 0 : S_FEATURES_OK)));
}

void vio_kick(struct vio *v, struct vq *q)
{
    barrier();
    if (v->io)
        outw(v->io + L_QUEUE_NOTIFY, q->index);
    else
        *(volatile uint16_t *)(v->notify + (uint32_t)q->notify_off * v->notify_mult) = q->index;
}

uint8_t vio_isr(struct vio *v)
{
    return v->io ? inb(v->io + L_ISR) : *v->isr;
}

uint8_t vio_cfg8(struct vio *v, int off)
{
    if (v->io)
        return inb((uint16_t)(v->io + L_CONFIG + off));
    return v->dev ? v->dev[off] : 0;
}

uint32_t vio_cfg32(struct vio *v, int off)
{
    if (v->io)
        return inl((uint16_t)(v->io + L_CONFIG + off));
    return v->dev ? *(volatile uint32_t *)(v->dev + off) : 0;
}

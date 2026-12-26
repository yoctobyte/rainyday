/* Rainyday: the virtio transports. PCI, both kinds: the legacy one (0.9.5:
   registers in I/O space, BAR 0) and virtio 1.x's (the "modern" one:
   structures in memory BARs, found by vendor capabilities); a
   transitional device, which offers both, is driven the legacy way. And
   virtio-mmio (version 2), the microVMs' (Firecracker, QEMU's microvm):
   registers in memory, the devices named on the command line. The drivers
   (virtio-blk, virtio-net) see only this. */
#ifndef RAINYDAY_VIRTIO_H
#define RAINYDAY_VIRTIO_H
#include <stdint.h>
#include "config.h"
#include "pci.h"
#include "../endian.h"
#include "asm/barrier.h"

#define VIRTIO_VENDOR 0x1AF4

struct vio {
    struct pci_dev pci;
    uint16_t io;                        /* legacy: the I/O base; 0: modern */
    volatile uint8_t *common, *notify, *isr, *dev;   /* modern */
    uint32_t notify_mult;
    int msix;                           /* its interrupts come by MSI-X */
    int msix_vec;                       /* (its vector: vio_irq_off frees it) */
    volatile uint8_t *mmio;             /* virtio-mmio: its registers (else 0) */
    uint64_t mmio_base;
    uint32_t gsi;                       /* ... and its interrupt */
};

/* a split virtqueue: the descriptors and the available ring, then the used
   ring from the next page boundary, in 3 pages of the kernel image */
struct vq_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags, next;
};
#define VQ_NEXT  1
#define VQ_WRITE 2
/* a ring of up to VQ_MAXSIZE entries: in the legacy layout, the
   descriptors and the driver's ring (16 + 2 bytes an entry), page
   aligned, then the device's (8 an entry): 7 pages for 1024. A legacy
   device's size is its own, not the driver's (VirtualBox's is above 256) */
#define VQ_MAXSIZE 1024
#define VQ_MEM   (7 * 4096)

struct vq {
    uint16_t index, size, last_used;
    uint16_t notify_off;
    struct vq_desc *desc;
    volatile uint16_t *avail;           /* flags, idx, ring[size] */
    volatile uint8_t *used;             /* flags, idx, ring[size] of {u32 id, u32 len} */
};

/* What is in them is little-endian (virtio 1.x; a legacy device's is the
   CPU's order, and no big-endian CPU here drives one: vio_open) */
static inline void vq_set(struct vq *q, uint16_t i, uint64_t addr, uint32_t len, uint16_t flags, uint16_t next)
{
    q->desc[i].addr = to_le64(addr);
    q->desc[i].len = to_le32(len);
    q->desc[i].flags = to_le16(flags);
    q->desc[i].next = to_le16(next);
}

static inline void vq_give(struct vq *q, uint16_t id)   /* the chain from descriptor id to the device */
{
    uint16_t idx = to_le16(q->avail[1]);
    q->avail[2 + idx % q->size] = to_le16(id);
    dma_wmb();
    q->avail[1] = to_le16((uint16_t)(idx + 1));
}

static inline uint16_t vq_used_idx(const struct vq *q) { return to_le16(*(volatile uint16_t *)(q->used + 2)); }

static inline uint32_t vq_used_id(const struct vq *q, uint16_t n, uint32_t *len)        /* the n-th it gave back */
{
    volatile uint32_t *e = (volatile uint32_t *)(q->used + 4 + 8 * (n % q->size));
    *len = to_le32(e[1]);
    return to_le32(e[0]);
}

/* the nth device of a kind (1: net, 2: blk), transitional ones first */
int vio_find(int type, int nth, struct pci_dev *out);
/* reset it and say a driver is here; -1: not a device this can drive */
int vio_open(struct vio *v, const struct pci_dev *d);
/* the same for the nth virtio-mmio device of a kind; -1: there is none */
int vio_open_mmio(struct vio *v, int type, int nth);
/* suspend to RAM: reset (quiet); after the wake, as vio_open left it */
void vio_stop(struct vio *v);
void vio_restart(struct vio *v);
void vio_set_pm(struct vio *v, void (*suspend)(void *), void (*resume)(void *), void *arg);      /* (on PCI: claimed already) */
/* virtio_mmio.device=SIZE@BASE:IRQ[:ID] from the command line (as
   Linux's); -1: not understood */
#ifdef CONFIG_VIRTIO
int virtio_mmio_param(const char *s);
void virtio_mmio_add(uint64_t base, uint64_t size, uint32_t gsi);       /* one the firmware's tables name */
void virtio_mmio_suspend(void *keep);   /* before a sleep: each quiet, but the one whose driver's argument is keep */
void virtio_mmio_resume(void);          /* after: each set up again */
#else
static inline void virtio_mmio_add(uint64_t base, uint64_t size, uint32_t gsi) { (void)base; (void)size; (void)gsi; }
static inline void virtio_mmio_suspend(void *keep) { (void)keep; }
static inline void virtio_mmio_resume(void) { }
static inline int virtio_mmio_param(const char *s) { (void)s; return -1; }
#endif
/* where it is, for messages: "0:3.0" or "mmio 0xd0000000" */
void vio_where(struct vio *v, char *buf, int n);
/* the features it offers; take those of want it has (version 1 added on a
   modern device); the features agreed, or -1 when the device refuses */
int64_t vio_negotiate(struct vio *v, uint64_t want);
/* queue index in mem (VQ_MEM bytes, page aligned): at most max entries,
   but a legacy device's fixed size may be more (up to VQ_MAXSIZE); the
   caller uses as many of them as it has buffers for */
int vio_queue(struct vio *v, int index, uint8_t *mem, uint16_t max, struct vq *q);
/* its interrupt to fn: MSI-X for a modern device that has it, else its line */
void vio_irq(struct vio *v, void (*fn)(void));
void vio_irq_off(struct vio *v);         /* (a driver letting go) its MSI-X off and freed */
void vio_ready(struct vio *v);
void vio_kick(struct vio *v, struct vq *q);
uint8_t vio_isr(struct vio *v);         /* (reading acknowledges) */
uint8_t vio_cfg8(struct vio *v, int off);   /* the device's own configuration */
uint32_t vio_cfg32(struct vio *v, int off);
void vio_cfg8_set(struct vio *v, int off, uint8_t x);

#if defined CONFIG_VIRTIO && defined CONFIG_INPUT
void virtio_input_init(void);           /* keyboards, mice, tablets (virtio_input.c) */
#else
static inline void virtio_input_init(void) {}
#endif

#define VIO_F_VERSION_1 (1ULL << 32)

#endif

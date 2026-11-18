/* Rainyday: virtio-blk, on either virtio PCI transport (dev/virtio.c). One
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
#include "virtio.h"
#include "asm/layout.h"
#include "../mm.h"
#include "dma.h"
#include "asm/io.h"
#include "asm/barrier.h"
#include "asm/cpu.h"
#include "../fs.h"

#define F_RO               (1u << 5)

#define T_IN  0
#define T_OUT 1

#define DESC_NEXT  VQ_NEXT
#define DESC_WRITE VQ_WRITE

#define QMAX 256

struct blk_req {
    uint32_t type, reserved;
    uint64_t sector;
};

#define NVD 4                           /* disks: vda .. vdd */

/* one disk's queue, bounce buffer and request, in the kernel image (which
   is physically contiguous) */
struct vd {
    uint8_t qmem[VQ_MEM] __attribute__((aligned(4096)));
    uint8_t bounce[BLK_MAX_SECTORS * 512] __attribute__((aligned(4096)));
    struct blk_req req __attribute__((aligned(16)));
    volatile uint8_t status;
    struct vio vio;
    struct vq q;
    int busy, done_chan;
};

static struct vd vds[NVD] __attribute__((aligned(4096)));
static int nvd;

static uint16_t used_idx(struct vd *v)
{
    return *(volatile uint16_t *)(v->q.used + 2);
}

/* one line may be shared: every disk on it looks (one by MSI-X has no
   interrupt status to look at; waking it when it is not done costs
   only a look) */
static void blk_irq(void)
{
    for (int i = 0; i < nvd; i++)
        if (vds[i].vio.msix || (vio_isr(&vds[i].vio) & 1))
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
    struct vq_desc *desc = v->q.desc;
    desc[0].addr = dma_addr(&v->req);
    desc[0].len = sizeof v->req;
    desc[0].flags = DESC_NEXT;
    desc[0].next = 1;
    desc[1].addr = dma_addr(v->bounce);
    desc[1].len = nsect * 512;
    desc[1].flags = DESC_NEXT | (write ? 0 : DESC_WRITE);
    desc[1].next = 2;
    desc[2].addr = dma_addr((const void *)&v->status);
    desc[2].len = 1;
    desc[2].flags = DESC_WRITE;
    desc[2].next = 0;
    uint16_t idx = v->q.avail[1];
    v->q.avail[2 + idx % v->q.size] = 0;
    dma_wmb();
    v->q.avail[1] = (uint16_t)(idx + 1);
    vio_kick(&v->vio, &v->q);
    while (used_idx(v) == v->q.last_used) {
        if (current && current->state == P_RUNNING)
            sleep_nointr(&v->done_chan);        /* the interrupt wakes us */
        else
            cpu_relax();
    }
    dma_rmb();
    v->q.last_used++;
    int r = v->status == 0 ? 0 : -EIO;
    if (r == 0 && !write)
        memcpy(buf, v->bounce, nsect * 512);
    v->busy = 0;
    wakeup(&v->busy);
    return r;
}

/* v->vio opened (on either transport): the disk vd<n> */
static int vd_init(struct vd *v, int n)
{
    int64_t features = vio_negotiate(&v->vio, F_RO);
    if (features < 0)
        return -1;
    int ro = (features & F_RO) != 0;
    vio_irq(&v->vio, blk_irq);
    if (vio_queue(&v->vio, 0, v->qmem, QMAX, &v->q) < 0 || v->q.size < 3)
        return -1;
    uint64_t capacity = (uint64_t)vio_cfg32(&v->vio, 0) | ((uint64_t)vio_cfg32(&v->vio, 4) << 32);
    vio_ready(&v->vio);
    char name[8];
    ksnprintf(name, sizeof name, "vd%c", 'a' + n);
    if (!blk_add(name, DEV(VD_MAJOR, n * VD_MINORS), capacity, ro, vd_rw, v))
        return -1;
    char where[24];
    vio_where(&v->vio, where, sizeof where);
    kprintf("rainyday: virtio-blk %s at %s (%s, %s), %llu MiB%s\n", name, where,
            v->vio.io ? "legacy" : "1.x", v->vio.msix ? "MSI-X" : v->vio.mmio ? "its GSI" : "its interrupt line",
            capacity / 2048, ro ? ", read-only" : "");
    return 0;
}

/* every virtio disk: on PCI in its order, then the virtio-mmio ones */
int virtio_blk_init(void)
{
    struct pci_dev d;
    for (int i = 0; nvd < NVD && vio_find(2, i, &d) == 0; i++)
        if (vio_open(&vds[nvd].vio, &d) == 0 && vd_init(&vds[nvd], nvd) == 0) {
            pci_claim(&d, "virtio-pci");
            nvd++;
        }
    for (int i = 0; nvd < NVD && vio_open_mmio(&vds[nvd].vio, 2, i) == 0; i++)
        if (vd_init(&vds[nvd], nvd) == 0)
            nvd++;
    return nvd;
}

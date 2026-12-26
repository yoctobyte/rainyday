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
#include "pci.h"
#include "asm/layout.h"
#include "../mm.h"
#include "dma.h"
#include "asm/io.h"
#include "asm/barrier.h"
#include "asm/cpu.h"
#include "../fs.h"

#define F_RO               (1u << 5)
#define F_FLUSH            (1u << 9)    /* it has a write cache, and takes T_FLUSH */
#define F_DISCARD          (1u << 13)   /* it takes T_DISCARD (0222) */

#define T_IN    0
#define T_OUT   1
#define T_FLUSH 4
#define T_DISCARD 11                    /* (a segment: sector, num_sectors, flags) */

/* the configuration's discard limits (with F_DISCARD) */
#define CFG_MAX_DISCARD_SECTORS 36
#define CFG_MAX_DISCARD_SEG     40
#define CFG_DISCARD_ALIGN       44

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
    uint64_t features;                  /* those asked for (again after a wake) */
    int gone;                           /* let go (an eject): its requests fail, its slot free again */
    struct blkdev *blk;
};

static struct vd vds[NVD] __attribute__((aligned(4096)));
static int nvd;

static uint16_t used_idx(struct vd *v)
{
    return vq_used_idx(&v->q);
}

/* one line may be shared: every disk on it looks (one by MSI-X has no
   interrupt status to look at; waking it when it is not done costs
   only a look) */
static void blk_irq(void)
{
    for (int i = 0; i < nvd; i++)
        if (!vds[i].gone && (vds[i].vio.msix || (vio_isr(&vds[i].vio) & 1)))
            wakeup(&vds[i].done_chan);
}

/* one request: len bytes (nsect sectors at sector; a discard's segment)
   to or from buf (any kernel memory); a flush has none */
static int request(struct blkdev *d, uint32_t type, uint64_t sector, void *buf, uint32_t len)
{
    struct vd *v = d->priv;
    int write = type == T_OUT || type == T_DISCARD;     /* (the device reads it) */
    while (v->busy)
        sleep_nointr(&v->busy);
    if (v->gone)
        return -EIO;                    /* (let go while it waited) */
    v->busy = 1;
    v->req.type = to_le32(type);
    v->req.reserved = 0;
    v->req.sector = to_le64(sector);
    v->status = 0xFF;
    if (write)
        memcpy(v->bounce, buf, len);
    vq_set(&v->q, 0, dma_addr(&v->req), sizeof v->req, DESC_NEXT, 1);
    if (len)
        vq_set(&v->q, 1, dma_addr(v->bounce), len, (uint16_t)(DESC_NEXT | (write ? 0 : DESC_WRITE)), 2);
    vq_set(&v->q, len ? 2 : 1, dma_addr((const void *)&v->status), 1, DESC_WRITE, 0);
    vq_give(&v->q, 0);
    vio_kick(&v->vio, &v->q);
    while (used_idx(v) == v->q.last_used && !v->gone) {
        if (current && current->state == P_RUNNING)
            sleep_nointr(&v->done_chan);        /* the interrupt wakes us */
        else
            cpu_relax();
    }
    if (v->gone && used_idx(v) == v->q.last_used) {
        v->busy = 0;                    /* (let go meanwhile: the device reset, nothing more written here) */
        wakeup(&v->busy);
        return -EIO;
    }
    dma_rmb();
    v->q.last_used++;
    int r = v->status == 0 ? 0 : -EIO;
    if (r == 0 && type == T_IN)
        memcpy(buf, v->bounce, len);
    v->busy = 0;
    wakeup(&v->busy);
    return r;
}

static int vd_rw(struct blkdev *d, uint64_t sector, void *buf, uint32_t nsect, int write)
{
    return request(d, write ? T_OUT : T_IN, sector, buf, nsect * 512);
}

static int vd_discard(struct blkdev *d, uint64_t sector, uint64_t nsect)
{
    struct { uint64_t sector; uint32_t num, flags; } seg = { to_le64(sector), to_le32((uint32_t)nsect), 0 };
    return request(d, T_DISCARD, 0, &seg, sizeof seg);     /* (blk_discard: nsect within discard_max) */
}

static int vd_flush(struct blkdev *d)
{
    return request(d, T_FLUSH, 0, 0, 0);
}

/* suspend to RAM: the request under way finished, none after (the disk
   held busy until the wake), then the device reset */
static void vd_suspend(void *arg)
{
    struct vd *v = arg;
    while (v->busy)
        sleep_nointr(&v->busy);
    v->busy = 1;
    vio_stop(&v->vio);
}

static void vd_resume(void *arg)
{
    struct vd *v = arg;
    vio_restart(&v->vio);
    if (vio_negotiate(&v->vio, v->features) < 0 || vio_queue(&v->vio, 0, v->qmem, QMAX, &v->q) < 0)
        kprintf("virtio-blk: not back after the wake\n");   /* (held busy: its I/O waits, as it would fail) */
    else {
        vio_ready(&v->vio);
        v->busy = 0;
    }
    wakeup(&v->busy);
}

/* v->vio opened (on either transport): the disk vd<n> */
static int vd_init(struct vd *v, int n)
{
    v->features = F_RO | F_FLUSH | F_DISCARD;
    int64_t features = vio_negotiate(&v->vio, v->features);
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
    struct blkdev *d = blk_add(name, DEV(VD_MAJOR, n * VD_MINORS), capacity, ro, vd_rw, v);
    if (!d)
        return -1;
    if (features & F_FLUSH)
        d->flush = vd_flush;
    uint32_t dmax = (features & F_DISCARD) ? vio_cfg32(&v->vio, CFG_MAX_DISCARD_SECTORS) : 0;
    if (dmax && vio_cfg32(&v->vio, CFG_MAX_DISCARD_SEG)) {
        d->discard = vd_discard;        /* (one segment a request) */
        d->discard_max = dmax;
        d->discard_gran = vio_cfg32(&v->vio, CFG_DISCARD_ALIGN);
    }
    v->blk = d;
    d->pm = v;
    char where[24];
    vio_where(&v->vio, where, sizeof where);
    kprintf("rainyday: virtio-blk %s at %s (%s, %s), %llu MiB%s\n", name, where,
            v->vio.io ? "legacy" : "1.x", v->vio.msix ? "MSI-X" : v->vio.mmio ? "its GSI" : "its interrupt line",
            capacity / 2048, ro ? ", read-only" : "");
    return 0;
}

/* let go (an eject, sysfs's unbind; in the deferred work, where nothing
   may sleep): the device reset (no more DMA), the disk gone (its
   partitions with it, a filesystem still mounted on it reading EIO), a
   request under way failed (its sleeper woken), its MSI-X freed. Its
   write cache flushed first when nothing else is under way. */
static int vd_release(void *arg)
{
    struct vd *v = arg;
    if (!v->busy && v->blk && v->blk->unflushed && v->blk->flush)
        v->blk->flush(v->blk);          /* (in the deferred work, no process: it polls) */
    vio_stop(&v->vio);
    v->gone = 1;
    vio_irq_off(&v->vio);
    pci_write32(&v->vio.pci, 0x04, pci_read32(&v->vio.pci, 0x04) & 0xFFF8u);
    kprintf("rainyday: virtio-blk %s: let go\n", v->blk ? v->blk->name : "?");
    if (v->blk)
        blk_remove(v->blk);
    v->blk = 0;
    wakeup(&v->done_chan);
    wakeup(&v->busy);
    return 0;
}

/* the PCI disk taken: in slot n (a free one, or one let go) */
static int vd_take(const struct pci_dev *d, int n)
{
    vds[n].gone = 1;                    /* (its interrupt not looked at until its structures are found) */
    if (n >= nvd)
        nvd = n + 1;                    /* (counted before its interrupt is on: blk_irq looks at it) */
    if (vio_open(&vds[n].vio, d) < 0)
        return -1;
    vds[n].gone = 0;
    if (vd_init(&vds[n], n) < 0) {
        vio_stop(&vds[n].vio);
        vds[n].gone = 1;
        return -1;
    }
    pci_claim(d, "virtio-pci");
    vio_set_pm(&vds[n].vio, vd_suspend, vd_resume, &vds[n]);
    pci_set_release(d, vd_release, &vds[n]);
    return 0;
}

/* a virtio disk hot-added: its partitions read, its nodes made */
static int hot_probe(const struct pci_dev *d)
{
    if (d->vendor != VIRTIO_VENDOR || (d->device != 0x1001 && d->device != 0x1042))
        return -1;
    int n = 0;
    while (n < nvd && !(vds[n].gone && !vds[n].busy))
        n++;
    if (n == NVD || vd_take(d, n) < 0)
        return -1;
    blk_hot_add(vds[n].blk);
    return 0;
}

/* every virtio disk: on PCI in its order, then the virtio-mmio ones */
int virtio_blk_init(void)
{
    struct pci_dev d;
    pci_hot_driver(hot_probe);
    int taken = 0;
    for (int i = 0; taken < NVD && vio_find(2, i, &d) == 0; i++)
        if (vd_take(&d, taken) == 0)
            taken++;
    nvd = taken;                        /* (one that failed: its slot not counted) */
    for (int i = 0; nvd < NVD && vio_open_mmio(&vds[nvd].vio, 2, i) == 0; i++)
        if (vd_init(&vds[nvd], nvd) == 0) {
            vio_set_pm(&vds[nvd].vio, vd_suspend, vd_resume, &vds[nvd]);
            nvd++;
        }
    return nvd;
}

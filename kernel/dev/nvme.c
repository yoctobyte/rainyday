/* Rainyday: NVMe disks (VMware's default disk for new machines, offered by
   VirtualBox, QEMU's -device nvme), written from the NVM Express Base
   Specification 1.4. The controller's registers are memory mapped (BAR 0);
   it is driven through an admin queue pair and one I/O queue pair, one
   request at a time per controller (as ahci.c does per port), through a
   bounce buffer in the kernel image (physically contiguous, so a PRP list
   of its pages describes it). Each namespace is a disk: nvme0n1,
   nvme0n2, ... (major 259, 16 minors each); its partitions nvme0n1p1, ...
   Namespaces with blocks other than 512 bytes are listed and left alone. */
#include <stdint.h>
#include "blk.h"
#include "../proc.h"
#include "../errno.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../endian.h"
#include "pci.h"
#include "asm/layout.h"
#include "../mm.h"
#include "dma.h"
#include "asm/io.h"
#include "asm/barrier.h"
#include "asm/cpu.h"
#include "../fs.h"
#include "asm/clock.h"

#define NVME_MAJOR  259
#define NVME_MINORS 16
#define NCTRL       4
#define NNS         8                   /* disks (namespaces), over all controllers */
#define QSIZE       16                  /* entries per queue */

/* the controller's registers */
#define R_CAP   0x00                    /* 64 bits: MQES 15:0, TO 31:24, DSTRD 35:32, CSS 44:37 */
#define R_VS    0x08
#define R_INTMS 0x0C                    /* interrupt mask set, and clear (pin and MSI only) */
#define R_INTMC 0x10
#define R_CC    0x14
#define R_CSTS  0x1C
#define R_AQA   0x24
#define R_ASQ   0x28
#define R_ACQ   0x30
#define DOORBELLS 0x1000

#define CC_EN       1u
#define CC_IOSQES   (6u << 16)          /* submission entries of 2^6 = 64 bytes */
#define CC_IOCQES   (4u << 20)          /* completion entries of 2^4 = 16 bytes */
#define CSTS_RDY    1u
#define CSTS_CFS    2u                  /* controller fatal status */
#define CC_SHN_NORMAL (1u << 14)        /* shutdown notification: a normal one */
#define CSTS_SHST_MASK (3u << 2)
#define CSTS_SHST_DONE (2u << 2)        /* shutdown processing complete */

/* admin commands */
#define A_CREATE_SQ 0x01
#define A_CREATE_CQ 0x05
#define A_IDENTIFY  0x06
#define A_SET_FEATURES 0x09
/* NVM commands */
#define N_FLUSH     0x00
#define N_WRITE     0x01
#define N_READ      0x02
#define N_DSM       0x09                /* Dataset Management: with AD, Deallocate (0222's discard) */

struct sqe {                            /* a submission queue entry (in a queue: little-endian) */
    uint32_t cdw0;                      /* opcode 7:0, command id 31:16 */
    uint32_t nsid;
    uint32_t rsvd[2];
    uint64_t mptr;
    uint64_t prp1, prp2;
    uint32_t cdw10, cdw11, cdw12, cdw13, cdw14, cdw15;
};

struct cqe {                            /* a completion queue entry */
    uint32_t dw0, rsvd;
    uint16_t sqhd, sqid;
    uint16_t cid;
    uint16_t status;                    /* phase tag in bit 0, the status above it */
};

struct queue {
    struct sqe *sq;
    struct cqe *cq;
    int qid;
    uint16_t sq_tail, cq_head, cid;
    int phase;                          /* the phase tag a new completion carries */
};

struct ctrl {
    volatile uint8_t *regs;
    uint32_t dstrd;                     /* the doorbell stride, in bytes */
    uint64_t timeout_ms;                /* CAP.TO */
    int irq;                            /* its interrupt is installed: requests sleep */
    int pin;                            /* ... and it is the (level-triggered) line */
    int busy, done_chan;
    int bus, dev, fn;
    uint32_t max_sect;                  /* per command (MDTS), in 512-byte sectors */
    int vwc;                            /* a volatile write cache: Flush means something */
    int dsm;                            /* ONCS: it takes Dataset Management */
    uint64_t shutdown_ms;               /* how long it may take (RTD3E) */
    struct pci_dev pci;
    int gone;                           /* let go (an eject): its commands fail, its slot free again */
    int vec, how;                       /* its MSI-X or MSI vector (-1: its line), how it interrupts */
    struct queue admin, io;
    /* what the controller reads and writes (in the kernel image: contiguous) */
    struct sqe asq[QSIZE] __attribute__((aligned(4096)));
    struct cqe acq[QSIZE] __attribute__((aligned(4096)));
    struct sqe iosq[QSIZE] __attribute__((aligned(4096)));
    struct cqe iocq[QSIZE] __attribute__((aligned(4096)));
    uint64_t prp_list[512] __attribute__((aligned(4096)));
    uint8_t bounce[BLK_MAX_SECTORS * 512] __attribute__((aligned(4096)));
};

struct ns {
    struct ctrl *c;
    uint32_t nsid;
    struct blkdev *blk;
};

static struct ctrl ctrls[NCTRL];
static int nctrl;
static struct ns nss[NNS];
static int nns;

static uint32_t rd(struct ctrl *c, int off)
{
    return readl(c->regs + off);
}

static void wr(struct ctrl *c, int off, uint32_t v)
{
    writel(v, c->regs + off);
}

static void wr64(struct ctrl *c, int off, uint64_t v)
{
    wr(c, off, (uint32_t)v);
    wr(c, off + 4, (uint32_t)(v >> 32));
}

static int wait_csts(struct ctrl *c, uint32_t mask, uint32_t want)
{
    for (uint64_t until = clock_ns() + c->timeout_ms * 1000000; ; ) {
        uint32_t s = rd(c, R_CSTS);
        if ((s & mask) == want)
            return 0;
        if (s == 0xFFFFFFFFu || clock_ns() > until)
            return -1;
        cpu_relax();
    }
}

/* (a line stays raised until the completion is taken: masked here, and
   unmasked by whoever sleeps for one, right before each sleep. Not at the
   submission alone: the interrupt of a command that was done before its
   submitter slept can still be on its way, latched by the interrupt
   controller (a RISC-V PLIC), come during the next command and mask that
   one's: it then waited for ever.) */
static void nvme_irq(void)
{
    for (int i = 0; i < nctrl; i++) {
        if (ctrls[i].gone)
            continue;
        if (ctrls[i].pin)
            wr(&ctrls[i], R_INTMS, 1);
        wakeup(&ctrls[i].done_chan);
    }
}

static int cq_ready(struct queue *q)
{
    return (to_le16(*(volatile uint16_t *)&q->cq[q->cq_head].status) & 1) == q->phase;
}

/* e as the controller reads it */
static void sqe_put(struct sqe *q, const struct sqe *e)
{
    *q = (struct sqe){ to_le32(e->cdw0), to_le32(e->nsid), { 0, 0 }, to_le64(e->mptr), to_le64(e->prp1), to_le64(e->prp2),
                       to_le32(e->cdw10), to_le32(e->cdw11), to_le32(e->cdw12), to_le32(e->cdw13),
                       to_le32(e->cdw14), to_le32(e->cdw15) };
}

/* what Identify put at an offset of the bounce buffer */
static uint32_t said32(const struct ctrl *c, int off) { return to_le32(*(const uint32_t *)(c->bounce + off)); }

/* submit e on q and wait for its completion: 0, or -EIO */
static int submit(struct ctrl *c, struct queue *q, struct sqe *e, int may_sleep)
{
    e->cdw0 = (e->cdw0 & 0xFFFF) | (uint32_t)++q->cid << 16;
    sqe_put(&q->sq[q->sq_tail], e);
    q->sq_tail = (uint16_t)((q->sq_tail + 1) % QSIZE);
    dma_wmb();
    wr(c, DOORBELLS + (2 * q->qid) * (int)c->dstrd, q->sq_tail);
    uint64_t until = clock_ns() + c->timeout_ms * 1000000;
    while (!cq_ready(q)) {
        if (c->gone)
            return -EIO;                /* (let go meanwhile: the controller off, nothing more written) */
        if (clock_ns() > until) {
            kprintf("rainyday: nvme at %d:%d.%d: command %#x timed out\n", c->bus, c->dev, c->fn,
                    e->cdw0 & 0xFF);
            return -EIO;
        }
        if (may_sleep && c->irq && current && current->state == P_RUNNING) {
            if (c->pin)
                wr(c, R_INTMC, 1);      /* (each time: nvme_irq) */
            sleep_nointr(&c->done_chan);        /* the interrupt wakes us */
        } else {
            cpu_relax();
        }
    }
    dma_rmb();
    struct cqe done = q->cq[q->cq_head];
    q->cq_head = (uint16_t)((q->cq_head + 1) % QSIZE);
    if (q->cq_head == 0)
        q->phase ^= 1;
    wr(c, DOORBELLS + (2 * q->qid + 1) * (int)c->dstrd, q->cq_head);
    uint16_t status = to_le16(done.status) >> 1;
    if (status) {
        kprintf("rainyday: nvme at %d:%d.%d: command %#x failed (status %#x)\n", c->bus, c->dev, c->fn,
                e->cdw0 & 0xFF, status);
        return -EIO;
    }
    return 0;
}

/* the bounce buffer's first bytes, as PRP1 and PRP2 (a list past two pages) */
static void prps(struct ctrl *c, struct sqe *e, uint32_t bytes)
{
    uint64_t pa = dma_addr(c->bounce);
    uint32_t pages = (bytes + 4095) / 4096;
    e->prp1 = pa;
    if (pages == 2)
        e->prp2 = pa + 4096;
    else if (pages > 2) {
        for (uint32_t i = 1; i < pages; i++)
            c->prp_list[i - 1] = to_le64(pa + 4096ULL * i);
        e->prp2 = dma_addr(c->prp_list);
    }
}

static int admin(struct ctrl *c, uint8_t op, uint32_t nsid, uint32_t cdw10, uint32_t cdw11, uint64_t prp1)
{
    struct sqe e;
    memset(&e, 0, sizeof e);
    e.cdw0 = op;
    e.nsid = nsid;
    e.prp1 = prp1;
    e.cdw10 = cdw10;
    e.cdw11 = cdw11;
    return submit(c, &c->admin, &e, 0);
}

static int identify(struct ctrl *c, uint32_t cns, uint32_t nsid)
{
    memset(c->bounce, 0, 4096);
    return admin(c, A_IDENTIFY, nsid, cns, 0, dma_addr(c->bounce));
}

static int ns_flush(struct blkdev *d)
{
    struct ns *n = d->priv;
    struct ctrl *c = n->c;
    while (c->busy)
        sleep_nointr(&c->busy);
    if (c->gone)
        return -EIO;
    c->busy = 1;
    struct sqe e;
    memset(&e, 0, sizeof e);
    e.cdw0 = N_FLUSH;
    e.nsid = n->nsid;
    int r = submit(c, &c->io, &e, 1);
    c->busy = 0;
    wakeup(&c->busy);
    return r;
}

static int ns_rw(struct blkdev *d, uint64_t sector, void *buf, uint32_t nsect, int write)
{
    struct ns *n = d->priv;
    struct ctrl *c = n->c;
    while (c->busy)
        sleep_nointr(&c->busy);
    if (c->gone)
        return -EIO;                    /* (its disk went while it waited) */
    c->busy = 1;
    int r = 0;
    uint8_t *p = buf;
    while (nsect && r == 0) {
        uint32_t k = nsect < c->max_sect ? nsect : c->max_sect;
        if (write)
            memcpy(c->bounce, p, k * 512);
        struct sqe e;
        memset(&e, 0, sizeof e);
        e.cdw0 = write ? N_WRITE : N_READ;
        e.nsid = n->nsid;
        prps(c, &e, k * 512);
        e.cdw10 = (uint32_t)sector;
        e.cdw11 = (uint32_t)(sector >> 32);
        e.cdw12 = k - 1;                /* (0-based) */
        r = submit(c, &c->io, &e, 1);
        if (r == 0 && !write)
            memcpy(p, c->bounce, k * 512);
        sector += k;
        p += k * 512;
        nsect -= k;
    }
    c->busy = 0;
    wakeup(&c->busy);
    return r;
}

/* nsect sectors (its LBAs: 512 bytes) at sector deallocated: one range */
static int ns_discard(struct blkdev *d, uint64_t sector, uint64_t nsect)
{
    struct ns *n = d->priv;
    struct ctrl *c = n->c;
    while (c->busy)
        sleep_nointr(&c->busy);
    if (c->gone)
        return -EIO;
    c->busy = 1;
    struct { uint32_t cattr, nlb; uint64_t slba; } range = { 0, to_le32((uint32_t)nsect), to_le64(sector) };
    memset(c->bounce, 0, 4096);
    memcpy(c->bounce, &range, sizeof range);
    struct sqe e;
    memset(&e, 0, sizeof e);
    e.cdw0 = N_DSM;
    e.nsid = n->nsid;
    prps(c, &e, 4096);
    e.cdw10 = 0;                        /* (one range, 0-based) */
    e.cdw11 = 1u << 2;                  /* AD: deallocate */
    int r = submit(c, &c->io, &e, 1);
    c->busy = 0;
    wakeup(&c->busy);
    return r;
}

/* each namespace that is there, as a disk */
static void namespaces(struct ctrl *c, int ci)
{
    if (identify(c, 1, 0) < 0)          /* the controller */
        return;
    uint32_t nn = said32(c, 516);
    uint8_t mdts = c->bounce[77];
    c->vwc = c->bounce[525] & 1;
    c->dsm = (c->bounce[520] >> 2) & 1;     /* (ONCS bit 2) */
    uint32_t rtd3e = said32(c, 88);  /* (microseconds; 0: not said) */
    c->shutdown_ms = rtd3e ? rtd3e / 1000 + 1 : 5000;
    if (c->shutdown_ms < 1000)
        c->shutdown_ms = 1000;
    if (c->shutdown_ms > 60000)
        c->shutdown_ms = 60000;
    c->max_sect = BLK_MAX_SECTORS;
    if (mdts && mdts < 5 && (4096u << mdts) / 512 < c->max_sect)
        c->max_sect = (4096u << mdts) / 512;  /* (the minimum page size, 4 KiB, is the unit) */
    uint32_t ids[64];
    int nid = 0;
    if (identify(c, 2, 0) == 0)         /* the active namespaces' ids (NVMe 1.1) */
        for (int i = 0; i < 64 && said32(c, 4 * i); i++)
            ids[nid++] = said32(c, 4 * i);
    else
        for (uint32_t i = 1; i <= nn && nid < 64; i++)
            ids[nid++] = i;
    for (int i = 0; i < nid; i++) {
        int k = 0;                      /* (a slot: a free one, or a let-go controller's) */
        while (k < nns && !(nss[k].c && nss[k].c->gone && !nss[k].c->busy))
            k++;
        if (k == NNS)
            break;
        if (identify(c, 0, ids[i]) < 0)
            continue;
        uint64_t nsze = to_le64(*(const uint64_t *)c->bounce);
        uint8_t flbas = c->bounce[26] & 0xF;
        uint32_t lbaf = said32(c, 128 + 4 * flbas);
        uint32_t lbads = (lbaf >> 16) & 0xFF, ms = lbaf & 0xFFFF;
        if (!nsze)
            continue;
        char name[16];
        ksnprintf(name, sizeof name, "nvme%dn%u", ci, ids[i]);
        if (lbads != 9 || ms) {
            kprintf("rainyday: nvme %s: blocks of %u bytes (+%u): left alone\n", name, 1u << lbads, ms);
            continue;
        }
        nss[k].c = c;
        nss[k].nsid = ids[i];
        struct blkdev *b = blk_add(name, DEV(NVME_MAJOR, k * NVME_MINORS), nsze, 0, ns_rw, &nss[k]);
        if (!b)
            continue;
        nss[k].blk = b;
        b->pm = c;
        if (c->vwc)
            b->flush = ns_flush;
        if (c->dsm) {
            b->discard = ns_discard;
            b->discard_max = 0xFFFFFFFFu;   /* (a range's count: 32 bits) */
        }
        kprintf("rainyday: nvme %s at %d:%d.%d, %llu MiB\n", name, c->bus, c->dev, c->fn, nsze / 2048);
        if (k == nns)
            nns++;
    }
}

/* reset, the admin queues, on, the I/O queue pair: at boot (first: who
   it is too) and again after a suspend to RAM */
static int bring_up(struct ctrl *c, int first)
{
    /* reset, then the admin queues, then on */
    if (rd(c, R_CC) & CC_EN) {
        wr(c, R_CC, rd(c, R_CC) & ~CC_EN);
        if (wait_csts(c, CSTS_RDY, 0) < 0)
            return -1;
    }
    memset(c->asq, 0, sizeof c->asq);
    memset(c->acq, 0, sizeof c->acq);
    memset(c->iosq, 0, sizeof c->iosq);
    memset(c->iocq, 0, sizeof c->iocq);
    memset(&c->admin, 0, sizeof c->admin);
    c->admin.sq = c->asq;
    c->admin.cq = c->acq;
    c->admin.phase = 1;
    memset(&c->io, 0, sizeof c->io);
    c->io.sq = c->iosq;
    c->io.cq = c->iocq;
    c->io.qid = 1;
    c->io.phase = 1;
    wr(c, R_AQA, (QSIZE - 1) << 16 | (QSIZE - 1));
    wr64(c, R_ASQ, dma_addr(c->asq));
    wr64(c, R_ACQ, dma_addr(c->acq));
    wr(c, R_CC, CC_IOCQES | CC_IOSQES | CC_EN);     /* NVM command set, 4 KiB pages */
    if (wait_csts(c, CSTS_RDY | CSTS_CFS, CSTS_RDY) < 0)
        return -1;
    /* who it is (at boot), then one I/O queue pair asked for (Set
       Features, Number of Queues: 0-based counts), then the pair:
       completions first, raising interrupt vector 0 */
    if ((first && identify(c, 1, 0) < 0) || admin(c, A_SET_FEATURES, 0, 0x07, 0, 0) < 0)
        return -1;
    if (admin(c, A_CREATE_CQ, 0, (QSIZE - 1) << 16 | 1, 1u << 1 | 1, dma_addr(c->iocq)) < 0 ||
        admin(c, A_CREATE_SQ, 0, (QSIZE - 1) << 16 | 1, 1u << 16 | 1, dma_addr(c->iosq)) < 0)
        return -1;
    return 0;
}

static void ctrl_suspend(void *arg);
static void ctrl_resume(void *arg);

static int ctrl_release(void *arg);

/* the controller taken, in slot ci (a free one, or one let go): its
   namespaces added; the number of them (-1: not taken) */
static int controller(const struct pci_dev *d, int ci)
{
    uint64_t bar = pci_bar_addr(d, 0);
    if (!bar || ci == NCTRL)
        return -1;
    struct ctrl *c = &ctrls[ci];
    memset(c, 0, (size_t)((uint8_t *)&c->asq - (uint8_t *)c));
    c->vec = -1;
    c->regs = ioremap(bar, 0x2000);
    if (!c->regs)
        return -1;
    c->bus = d->bus;
    c->dev = d->dev;
    c->fn = d->fn;
    c->pci = *d;
    pci_enable_mem_and_dma(d);
    uint64_t cap = rd(c, R_CAP) | (uint64_t)rd(c, R_CAP + 4) << 32;
    c->dstrd = 4u << ((cap >> 32) & 0xF);
    c->timeout_ms = ((cap >> 24) & 0xFF) * 500;
    if (c->timeout_ms < 500)
        c->timeout_ms = 500;
    uint32_t mqes = (uint32_t)(cap & 0xFFFF) + 1;
    if (!((cap >> 37) & 1) || ((cap >> 48) & 0xF) != 0 || mqes < QSIZE) {
        kprintf("rainyday: nvme at %d:%d.%d: no NVM command set, 4 KiB pages or %d-entry queues\n",
                d->bus, d->dev, d->fn, QSIZE);
        return -1;
    }
    /* the interrupt before any queue: a queue's MSI-X vector is taken
       when the queue is made (QEMU drops messages for one taken earlier) */
    int how = pci_msix_vec(d, nvme_irq, &c->vec) ? 2 : pci_irq_vec(d, nvme_irq, &c->vec);
    c->how = how;
    if (ci >= nctrl)
        nctrl = ci + 1;                 /* (counted: the handler looks at it) */
    if (bring_up(c, 1) < 0)
        goto dead;
    pci_claim(d, "nvme");
    pci_set_pm(d, ctrl_suspend, ctrl_resume, c);
    pci_set_release(d, ctrl_release, c);
    int n = 0;
    namespaces(c, ci);
    for (int k = 0; k < nns; k++)
        n += nss[k].c == c;
    if (!n)
        return 0;
    c->pin = how == 0;
    c->irq = 1;
    kprintf("rainyday: nvme at %d:%d.%d: NVMe %u.%u, %s\n", d->bus, d->dev, d->fn, rd(c, R_VS) >> 16,
            (rd(c, R_VS) >> 8) & 0xFF, how == 2 ? "MSI-X" : how ? "MSI" : "its interrupt line");
    return n;
dead:
    kprintf("rainyday: nvme at %d:%d.%d: no answer (status %#x)\n", d->bus, d->dev, d->fn, rd(c, R_CSTS));
    c->gone = 1;
    return -1;
}

/* the machine goes off or restarts (its caches flushed already): each
   controller told, so it saves what it keeps and is ready for the power
   to go (NVMe 2.0 3.6.3). Polled: the other CPUs are stopped. */
void nvme_shutdown(void)
{
    for (int i = 0; i < nctrl; i++) {
        struct ctrl *c = &ctrls[i];
        uint32_t cc = rd(c, R_CC);
        if (!(cc & CC_EN))
            continue;
        wr(c, R_CC, (cc & ~(3u << 14)) | CC_SHN_NORMAL);
        uint64_t keep = c->timeout_ms;
        c->timeout_ms = c->shutdown_ms;
        int r = wait_csts(c, CSTS_SHST_MASK, CSTS_SHST_DONE);
        c->timeout_ms = keep;
        if (r < 0)
            kprintf("rainyday: nvme at %d:%d.%d: shutdown not done in %llu ms\n", c->bus, c->dev, c->fn,
                    c->shutdown_ms);
    }
}

/* suspend to RAM: the command under way finished, none after (held busy
   until the wake), then the controller told to shut down (it keeps its
   cache's contents, as for a power off) */
static void ctrl_suspend(void *arg)
{
    struct ctrl *c = arg;
    while (c->busy)
        sleep_nointr(&c->busy);
    c->busy = 1;
    uint32_t cc = rd(c, R_CC);
    if (!(cc & CC_EN))
        return;
    wr(c, R_CC, (cc & ~(3u << 14)) | CC_SHN_NORMAL);
    uint64_t keep = c->timeout_ms;
    c->timeout_ms = c->shutdown_ms;
    if (wait_csts(c, CSTS_SHST_MASK, CSTS_SHST_DONE) < 0)
        kprintf("rainyday: nvme at %d:%d.%d: shutdown before the suspend not done\n", c->bus, c->dev, c->fn);
    c->timeout_ms = keep;
}

static void ctrl_resume(void *arg)
{
    struct ctrl *c = arg;
    pci_enable_mem_and_dma(&c->pci);
    if (bring_up(c, 0) < 0) {
        kprintf("rainyday: nvme at %d:%d.%d: not back after the wake (status %#x)\n", c->bus, c->dev, c->fn,
                rd(c, R_CSTS));
        return;                         /* (held busy: its I/O waits) */
    }
    c->busy = 0;
    wakeup(&c->busy);
}

/* let go (an eject, sysfs's unbind; in the deferred work, where nothing
   may sleep): its write cache flushed when no command is under way, the
   controller shut down and off (no more DMA), a command under way failed
   (its sleeper woken), its vector freed, its disks gone (a filesystem
   still mounted on one reading EIO) */
static int ctrl_release(void *arg)
{
    struct ctrl *c = arg;
    if (!c->busy && c->vwc)
        for (int k = 0; k < nns; k++)
            if (nss[k].c == c && nss[k].blk && nss[k].blk->unflushed)
                ns_flush(nss[k].blk);   /* (no process here: it polls) */
    uint32_t cc = rd(c, R_CC);
    if ((cc & CC_EN) && cc != 0xFFFFFFFFu) {
        wr(c, R_CC, (cc & ~(3u << 14)) | CC_SHN_NORMAL);
        uint64_t keep = c->timeout_ms;
        c->timeout_ms = c->shutdown_ms < 2000 ? c->shutdown_ms : 2000;   /* (the scheduler waits meanwhile) */
        wait_csts(c, CSTS_SHST_MASK, CSTS_SHST_DONE);
        c->timeout_ms = keep;
        wr(c, R_CC, rd(c, R_CC) & ~CC_EN);
    }
    c->gone = 1;
    if (c->how == 2)
        pci_msix_off(&c->pci, c->vec);
    else if (c->how == 1)
        pci_irq_off(&c->pci, c->vec);
    pci_write32(&c->pci, 0x04, pci_read32(&c->pci, 0x04) & 0xFFF8u);
    kprintf("rainyday: nvme at %d:%d.%d: let go\n", c->bus, c->dev, c->fn);
    for (int k = 0; k < nns; k++)
        if (nss[k].c == c && nss[k].blk) {
            blk_remove(nss[k].blk);
            nss[k].blk = 0;
        }
    wakeup(&c->done_chan);
    wakeup(&c->busy);
    return 0;
}

/* an NVMe controller hot-added: its disks' partitions read, their nodes made */
static int hot_probe(const struct pci_dev *d)
{
    if (pci_read32(d, 0x08) >> 8 != 0x010802)
        return -1;
    int ci = 0;
    while (ci < nctrl && !(ctrls[ci].gone && !ctrls[ci].busy))
        ci++;
    if (controller(d, ci) < 0)
        return -1;
    for (int k = 0; k < nns; k++)
        if (nss[k].c == &ctrls[ci] && nss[k].blk)
            blk_hot_add(nss[k].blk);
    return 0;
}

/* every NVMe controller (class 01, subclass 08, interface 02) */
int nvme_init(void)
{
    struct pci_dev d;
    pci_hot_driver(hot_probe);
    for (int i = 0; pci_find_class(0x010802, i, &d) == 0; i++)
        controller(&d, nctrl);
    return nns;
}

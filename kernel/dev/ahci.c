/* Rainyday: SATA disks behind an AHCI controller (the disk VirtualBox and
   VMware give a machine, and QEMU's q35 has one built in), written from
   the AHCI 1.3.1 and ATA8-ACS specifications. The controller's registers
   are memory mapped (BAR 5); each port has a list of 32 command slots, of
   which slot 0 is used: one request at a time per disk, as virtio_blk does,
   through a bounce buffer in the kernel image (physically contiguous).
   The disks are sda, sdb, ... (major 8, 16 minors each). ATAPI drives (a
   CD) are seen and left alone: the live image is loaded by the boot loader. */
#include <stdint.h>
#include "blk.h"
#include "../proc.h"
#include "../errno.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "pci.h"
#include "asm/layout.h"
#include "../mm.h"
#include "dma.h"
#include "asm/io.h"
#include "asm/barrier.h"
#include "asm/cpu.h"
#include "../fs.h"
#include "asm/clock.h"

#define SD_MAJOR   8
#define SD_MINORS  16
#define NSD        8

/* the controller (HBA) */
#define CAP        0x00
#define GHC        0x04                 /* 31 AHCI enable, 1 interrupts, 0 reset */
#define HBA_IS     0x08                 /* a bit per port with an interrupt */
#define PI         0x0C                 /* the ports implemented */
#define CAP2       0x24
#define BOHC       0x28                 /* BIOS/OS handoff */
#define GHC_AE     (1u << 31)
#define GHC_IE     (1u << 1)
#define GHC_HR     (1u << 0)
#define CAP_S64A   (1u << 31)

/* a port's registers, at 0x100 + 0x80 * port */
#define P_CLB      0x00                 /* the command list (1 KiB aligned) */
#define P_CLBU     0x04
#define P_FB       0x08                 /* the received FISes (256 aligned) */
#define P_FBU      0x0C
#define P_IS       0x10
#define P_IE       0x14
#define P_CMD      0x18
#define P_TFD      0x20                 /* the task file: status, error */
#define P_SIG      0x24
#define P_SSTS     0x28                 /* SATA status: is a device there */
#define P_SCTL     0x2C                 /* SATA control: DET 1 is a COMRESET */
#define P_SERR     0x30
#define P_CI       0x38                 /* commands issued */
#define CMD_ST     (1u << 0)
#define CMD_SUD    (1u << 1)
#define CMD_POD    (1u << 2)
#define CMD_FRE    (1u << 4)
#define CMD_FR     (1u << 14)
#define CMD_CR     (1u << 15)
#define TFD_ERR    0x01
#define TFD_DRQ    0x08
#define TFD_BSY    0x80
#define IS_DHRS    (1u << 0)            /* a device-to-host register FIS came */
#define IS_ERRORS  0x7DC00050u          /* task file, bus and interface errors */
#define SIG_ATA    0x00000101u
#define SIG_ATAPI  0xEB140101u

/* ATA commands */
#define ATA_IDENTIFY     0xEC
#define ATA_READ_DMA_EXT 0x25
#define ATA_WRITE_DMA_EXT 0x35
#define ATA_FLUSH        0xE7           /* FLUSH CACHE */
#define ATA_FLUSH_EXT    0xEA           /* FLUSH CACHE EXT */

struct cmd_header {                     /* one of the 32 in the command list */
    uint16_t flags;                     /* 4:0 the FIS's length in dwords, 6 write */
    uint16_t prdtl;                     /* entries in the table's region list */
    volatile uint32_t prdbc;            /* bytes moved */
    uint32_t ctba, ctbau;               /* the command table (128 aligned) */
    uint32_t reserved[4];
};

struct prd {                            /* a region of memory */
    uint32_t dba, dbau, reserved;
    uint32_t dbc;                       /* 21:0 bytes - 1; 31 interrupt when done */
};

struct cmd_table {
    uint8_t cfis[64];                   /* the command, as a register FIS */
    uint8_t acmd[16];
    uint8_t reserved[48];
    struct prd prd[1];
};

struct sd {
    volatile uint8_t *hba, *port;       /* its controller's registers, its port's */
    int irq;                            /* its interrupt is installed: requests sleep */
    int busy, done_chan;
    uint64_t sectors;
    uint8_t flush_cmd;                  /* 0: no write cache */
    int gone;                           /* let go (an eject): its commands fail, its slot free again */
    uint64_t irq_ns;                    /* ahci.stats: when its last interrupt came */
    uint16_t sata_cap, sata_sup, sata_en;   /* IDENTIFY words 76, 78, 79: its link power management */
    uint64_t st_n, st_bytes, st_irq, st_wake, st_irq_max, st_wake_max, st_slept;
    uint64_t st_copy, st_gap, st_last;  /* the copy out of buf; last done -> next issued */
    struct blkdev *blk;
    /* what the controller reads and writes (in the kernel image: contiguous) */
    struct cmd_header list[32] __attribute__((aligned(1024)));
    uint8_t fis[256] __attribute__((aligned(256)));
    struct cmd_table table __attribute__((aligned(128)));
    uint8_t bounce[BLK_MAX_SECTORS * 512] __attribute__((aligned(4096)));
    uint8_t *buf;                       /* the transfers' buffer: big (contiguous, AHCI_MAX_SECT), or bounce */
    uint32_t max_sect;
    /* a large raw read (more than BLK_MAX_SECTORS: blkdev_rw's, dd of the
       disk) reads the next as many sectors ahead into buf2 while it copies
       out (and while the caller copies to its user): the disk never waits
       for us. One command at a time all the same: whoever comes next
       settles it first (ra_settle); a write, or any other read, drops it. */
    uint8_t *buf2;                      /* 0: no read ahead */
    int ra;                             /* RA_NONE, RA_FLIGHT, RA_READY, RA_WRITE */
    int werr;                           /* a write left in flight failed: the next flush says so (EIO) */
    uint64_t ra_sector;
    uint32_t ra_nsect;
    uint8_t *ra_buf;
    uint64_t t0;                        /* (ahci.stats: when the command in flight was issued) */
};
#define AHCI_MAX_SECT 1024              /* 512 KiB a request: the per-command cost (~50 us) spread */
#define RA_NONE   0
#define RA_FLIGHT 1
#define RA_READY  2
/* a large write (a run of the block cache's) is left in flight too: its
   data is in buf or buf2 already, and the caller goes on (finding and
   copying the next run) while the disk writes. Only on a disk with a
   flush command: a failure is kept (werr) and the next flush, which
   fsync, sync and umount make, returns it. */
#define RA_WRITE  3

static struct sd sds[NSD];
static int nsd;

/* a controller and its disks (sds[disk[0]] .. sds[disk[ndisk - 1]]), for
   suspend and for letting go */
#define NHBA 4
static struct hba {
    struct pci_dev pci;
    volatile uint8_t *regs;
    int disk[NSD], ndisk;
    int vec, gone;                      /* its MSI vector (-1: its line); let go */
} hbas[NHBA];
static int nhba;
static void hba_suspend(void *arg);
static void hba_resume(void *arg);

static uint32_t rd(volatile uint8_t *base, int off)
{
    return readl(base + off);
}

static void wr(volatile uint8_t *base, int off, uint32_t v)
{
    writel(v, base + off);
}

/* wait until (reg & mask) == want, up to about ms milliseconds */
static int wait_reg(volatile uint8_t *base, int off, uint32_t mask, uint32_t want, uint64_t ms)
{
    for (uint64_t until = clock_ns() + ms * 1000000; ; ) {
        if ((rd(base, off) & mask) == want)
            return 0;
        if (clock_ns() > until)
            return -1;
        cpu_relax();
    }
}

/* (one handler for every controller: each disk looks at its port) */
static void ahci_irq(void)
{
    for (int i = 0; i < nsd; i++) {
        if (sds[i].gone || !sds[i].port)
            continue;
        uint32_t pis = rd(sds[i].port, P_IS);
        if (pis) {
            if (ahci_stats)
                sds[i].irq_ns = clock_ns();
            wr(sds[i].port, P_IS, pis & ~IS_ERRORS);   /* (errors stay for the waiter) */
            wakeup(&sds[i].done_chan);
        }
        wr(sds[i].hba, HBA_IS, rd(sds[i].hba, HBA_IS));
    }
}

static int port_start(struct sd *s);

/* after an error or a timeout the port's engine has stopped (or was
   stopped): started again, or the next command would wait on a dead
   engine for ever (0032) */
static void port_recover(struct sd *s)
{
    wr(s->port, P_IS, 0xFFFFFFFFu);
    if (port_start(s) < 0)
        kprintf("rainyday: ahci: the port did not restart\n");
}

/* one ATA command in slot 0: count sectors (or bytes, for IDENTIFY) to
   or from the bounce buffer */
static int cmd_issue(struct sd *s, uint8_t cmd, uint64_t lba, uint32_t count, uint32_t bytes, int write,
                     uint8_t *dbuf)
{
    struct cmd_header *h = &s->list[0];
    struct cmd_table *t = &s->table;
    memset(t, 0, sizeof *t);
    uint8_t *f = t->cfis;
    f[0] = 0x27;                        /* host to device, a register FIS */
    f[1] = 0x80;                        /* (a command, not the control register) */
    f[2] = cmd;
    f[4] = (uint8_t)lba;
    f[5] = (uint8_t)(lba >> 8);
    f[6] = (uint8_t)(lba >> 16);
    f[7] = 0x40;                        /* LBA addressing */
    f[8] = (uint8_t)(lba >> 24);
    f[9] = (uint8_t)(lba >> 32);
    f[10] = (uint8_t)(lba >> 40);
    f[12] = (uint8_t)count;
    f[13] = (uint8_t)(count >> 8);
    uint64_t pa = dma_addr(dbuf);
    if (bytes) {
        t->prd[0].dba = (uint32_t)pa;
        t->prd[0].dbau = (uint32_t)(pa >> 32);
        t->prd[0].dbc = (bytes - 1) | (1u << 31);
    }
    uint64_t ta = dma_addr(t);
    h->flags = (uint16_t)(5 | (write ? 1u << 6 : 0));     /* a 20-byte FIS */
    h->prdtl = bytes ? 1 : 0;
    h->prdbc = 0;
    h->ctba = (uint32_t)ta;
    h->ctbau = (uint32_t)(ta >> 32);
    dma_wmb();
    if (wait_reg(s->port, P_TFD, TFD_BSY | TFD_DRQ, 0, 1000) < 0)
        return -EIO;
    wr(s->port, P_IS, 0xFFFFFFFFu);
    s->t0 = ahci_stats ? clock_ns() : 0;
    if (ahci_stats && s->st_last && bytes > 512)
        s->st_gap += s->t0 - s->st_last;
    s->irq_ns = 0;
    wr(s->port, P_CI, 1);
    return 0;
}

static int cmd_wait(struct sd *s, uint8_t cmd, uint64_t lba, uint32_t bytes, int write);

static int command_into(struct sd *s, uint8_t cmd, uint64_t lba, uint32_t count, uint32_t bytes, int write,
                        uint8_t *dbuf)
{
    if (cmd_issue(s, cmd, lba, count, bytes, write, dbuf) < 0)
        return -EIO;
    return cmd_wait(s, cmd, lba, bytes, write);
}

static int command(struct sd *s, uint8_t cmd, uint64_t lba, uint32_t count, uint32_t bytes, int write)
{
    return command_into(s, cmd, lba, count, bytes, write, s->buf);
}

/* a read ahead in flight: waited for (its data kept if it came whole);
   a write left in flight: waited for (a failure kept for the next flush) */
static void ra_settle(struct sd *s)
{
    if (s->ra == RA_WRITE) {
        if (cmd_wait(s, ATA_WRITE_DMA_EXT, s->ra_sector, s->ra_nsect * 512, 1) < 0) {
            kprintf("rainyday: ahci: a write at sector %llu failed (the next flush returns EIO)\n",
                    (unsigned long long)s->ra_sector);
            s->werr = -EIO;
        }
        s->ra = RA_NONE;
        return;
    }
    if (s->ra != RA_FLIGHT)
        return;
    s->ra = cmd_wait(s, ATA_READ_DMA_EXT, s->ra_sector, s->ra_nsect * 512, 0) == 0 ? RA_READY : RA_NONE;
}

/* the command cmd_issue started: its end (an error: the port restarted) */
static int cmd_wait(struct sd *s, uint8_t cmd, uint64_t lba, uint32_t bytes, int write)
{
    struct cmd_header *h = &s->list[0];
    uint64_t t0 = s->t0;
    int slept = 0;
    /* (a flush may take long: the cache written out, ATA allows 30 s) */
    uint64_t limit = cmd == ATA_FLUSH || cmd == ATA_FLUSH_EXT ? 30000000000ULL : 5000000000ULL;
    for (uint64_t until = clock_ns() + limit; ; ) {
        uint32_t is = rd(s->port, P_IS);
        if (is & IS_ERRORS)
            break;
        if (!(rd(s->port, P_CI) & 1))
            break;
        if (s->gone)
            return -EIO;                /* (let go meanwhile: the port stopped, nothing more written) */
        if (clock_ns() > until) {
            kprintf("rainyday: ahci: command %#x at %llu: no answer (is %#x tfd %#x)\n", cmd, lba,
                    is, rd(s->port, P_TFD));
            port_recover(s);            /* (stops the slot, starts the engine again) */
            return -EIO;
        }
        if (current && current->state == P_RUNNING && s->irq) {
            slept = 1;
            sleep_nointr_until(&s->done_chan, ticks + 2);
        }   /* the interrupt wakes us; the time limit
                                                               holds if none comes (a disk's silence: 0032) */
        else
            cpu_relax();
    }
    uint32_t is = rd(s->port, P_IS), tfd = rd(s->port, P_TFD);
    if ((is & IS_ERRORS) || (tfd & TFD_ERR)) {
        kprintf("rainyday: ahci: command %#x at %llu failed (is %#x tfd %#x)\n", cmd, lba, is, tfd);
        port_recover(s);                /* (its errors acknowledged: no interrupt storm on INTx) */
        return -EIO;
    }
    if (ahci_stats && bytes > 512) {    /* (issue -> interrupt: the disk and link; -> noticed: our wakeup) */
        uint64_t t1 = clock_ns(), ti = s->irq_ns && s->irq_ns >= t0 ? s->irq_ns : t1;
        s->st_n++;
        s->st_bytes += bytes;
        s->st_irq += ti - t0;
        s->st_wake += t1 - ti;
        s->st_slept += slept;
        if (ti - t0 > s->st_irq_max)
            s->st_irq_max = ti - t0;
        if (t1 - ti > s->st_wake_max)
            s->st_wake_max = t1 - ti;
        if (s->st_bytes >= 256u << 20) {    /* (a line per 256 MiB) */
            kprintf("rainyday: ahci: %llu commands, %llu KiB: issue->irq avg %llu us max %llu, "
                    "irq->noticed avg %llu us max %llu, slept %llu, copy avg %llu us, gap avg %llu us\n",
                    s->st_n, s->st_bytes >> 10,
                    s->st_irq / s->st_n / 1000, s->st_irq_max / 1000, s->st_wake / s->st_n / 1000,
                    s->st_wake_max / 1000, s->st_slept, s->st_copy / s->st_n / 1000, s->st_gap / s->st_n / 1000);
            s->st_n = s->st_bytes = s->st_irq = s->st_wake = s->st_irq_max = s->st_wake_max = s->st_slept = 0;
            s->st_copy = s->st_gap = 0;
        }
    }
    if (bytes && !write && h->prdbc != bytes) {
        kprintf("rainyday: ahci: command %#x at %llu: %u of %u bytes\n", cmd, lba, h->prdbc, bytes);
        return -EIO;                    /* (short: the bounce buffer's old bytes would be passed on) */
    }
    return 0;
}

static int sd_rw(struct blkdev *d, uint64_t sector, void *buf, uint32_t nsect, int write)
{
    struct sd *s = d->priv;
    while (s->busy)
        sleep_nointr(&s->busy);
    if (s->gone)
        return -EIO;                    /* (its disk went while it waited) */
    s->busy = 1;
    if (write && nsect > BLK_MAX_SECTORS && s->buf2 && s->flush_cmd) {
        /* copied into the buffer the command in flight (if any) is not
           using, while it runs; then issued, and left in flight */
        uint8_t *into = s->ra != RA_NONE && s->ra_buf == s->buf ? s->buf2 : s->buf;
        memcpy(into, buf, nsect * 512);
        ra_settle(s);
        s->ra = RA_NONE;
        int r = cmd_issue(s, ATA_WRITE_DMA_EXT, sector, nsect, nsect * 512, 1, into);
        if (r == 0) {
            s->ra = RA_WRITE;
            s->ra_sector = sector;
            s->ra_nsect = nsect;
            s->ra_buf = into;
        }
        s->busy = 0;
        wakeup(&s->busy);
        return r;
    }
    ra_settle(s);
    uint8_t *data = s->buf;
    int r = 0;
    if (!write && s->ra == RA_READY && s->ra_sector == sector && s->ra_nsect >= nsect) {
        data = s->ra_buf;               /* (read ahead: already here) */
    } else {
        s->ra = RA_NONE;
        if (write)
            memcpy(s->buf, buf, nsect * 512);
        r = command(s, write ? ATA_WRITE_DMA_EXT : ATA_READ_DMA_EXT, sector, nsect, nsect * 512, write);
    }
    s->ra = RA_NONE;
    if (r == 0 && !write && nsect > BLK_MAX_SECTORS && s->buf2 && sector + 2ull * nsect <= s->sectors) {
        uint8_t *next = data == s->buf ? s->buf2 : s->buf;      /* (the one not being copied out) */
        if (cmd_issue(s, ATA_READ_DMA_EXT, sector + nsect, nsect, nsect * 512, 0, next) == 0) {
            s->ra = RA_FLIGHT;
            s->ra_sector = sector + nsect;
            s->ra_nsect = nsect;
            s->ra_buf = next;
        }
    }
    if (r == 0 && !write) {
        uint64_t c0 = ahci_stats ? clock_ns() : 0;
        memcpy(buf, data, nsect * 512);
        if (ahci_stats) {
            s->st_last = clock_ns();
            s->st_copy += s->st_last - c0;
        }
    }
    s->busy = 0;
    wakeup(&s->busy);
    return r;
}

static int sd_flush(struct blkdev *d)
{
    struct sd *s = d->priv;
    while (s->busy)
        sleep_nointr(&s->busy);
    if (s->gone)
        return -EIO;
    s->busy = 1;
    ra_settle(s);
    s->ra = RA_NONE;
    int r = command(s, s->flush_cmd, 0, 0, 0, 0);
    if (s->werr) {
        r = s->werr;                    /* (a write left in flight failed: said once) */
        s->werr = 0;
    }
    s->busy = 0;
    wakeup(&s->busy);
    return r;
}

/* stop the port's engines, give it its memory, start them */
static int port_start(struct sd *s)
{
    volatile uint8_t *p = s->port;
    wr(p, P_CMD, rd(p, P_CMD) & ~CMD_ST);
    if (wait_reg(p, P_CMD, CMD_CR, 0, 500) < 0)
        return -1;
    wr(p, P_CMD, rd(p, P_CMD) & ~CMD_FRE);
    if (wait_reg(p, P_CMD, CMD_FR, 0, 500) < 0)
        return -1;
    memset(s->list, 0, sizeof s->list);
    memset(s->fis, 0, sizeof s->fis);
    uint64_t cl = dma_addr(s->list), fb = dma_addr(s->fis);
    wr(p, P_CLB, (uint32_t)cl);
    wr(p, P_CLBU, (uint32_t)(cl >> 32));
    wr(p, P_FB, (uint32_t)fb);
    wr(p, P_FBU, (uint32_t)(fb >> 32));
    wr(p, P_SERR, 0xFFFFFFFFu);
    wr(p, P_IS, 0xFFFFFFFFu);
    wr(p, P_CMD, rd(p, P_CMD) | CMD_FRE | CMD_SUD | CMD_POD);
    if (wait_reg(p, P_TFD, TFD_BSY | TFD_DRQ, 0, 1000) < 0)
        return -1;
    wr(p, P_IE, IS_DHRS | IS_ERRORS);
    wr(p, P_CMD, rd(p, P_CMD) | CMD_ST);
    return 0;
}

/* IDENTIFY: the size, and whether it takes 48-bit addresses */
static int identify(struct sd *s)
{
    if (command(s, ATA_IDENTIFY, 0, 0, 512, 0) < 0)
        return -1;
    const uint16_t *w = (const uint16_t *)s->buf;
    if (!(w[83] & (1u << 10)))          /* (no LBA48: not a disk of this century) */
        return -1;
    s->sectors = (uint64_t)w[100] | (uint64_t)w[101] << 16 | (uint64_t)w[102] << 32 |
                 (uint64_t)w[103] << 48;
    s->sata_cap = w[76];
    s->sata_sup = w[78];
    s->sata_en = w[79];
    if (w[82] & (1u << 5))              /* a write cache */
        s->flush_cmd = (w[83] & (1u << 13)) ? ATA_FLUSH_EXT : ATA_FLUSH;
    if (s->sectors > 1ULL << 48)        /* (the FIS carries 48 bits: more would wrap onto the start) */
        s->sectors = 1ULL << 48;
    return s->sectors ? 0 : -1;
}

/* a disk's slot: a free one, or one let go (and not still in use) */
static int sd_slot(void)
{
    for (int i = 0; i < nsd; i++)
        if (sds[i].gone && !sds[i].busy)
            return i;
    return nsd < NSD ? nsd : -1;
}

static int hba_release(void *arg);

/* the controller taken (its record h): each disk on its ports; the number
   of them (-1: not taken) */
static int controller(const struct pci_dev *d, struct hba *h)
{
    uint32_t bar5 = pci_bar(d, 5);
    if (bar5 & 1)
        return -1;                      /* (I/O space: not AHCI) */
    uint64_t abar = bar5 & ~0xFu;
    if ((bar5 & 6) == 4)
        abar |= (uint64_t)pci_bar(d, 6) << 32;
    volatile uint8_t *hba = ioremap(abar, 0x1100);     /* (the registers of 32 ports) */
    if (!hba)
        return -1;
    pci_enable_mem_and_dma(d);
    if ((rd(hba, CAP2) & 1) && (rd(hba, BOHC) & 1)) {  /* the firmware owns it: ask */
        wr(hba, BOHC, rd(hba, BOHC) | 2);
        wait_reg(hba, BOHC, 1, 0, 1000);
    }
    wr(hba, GHC, rd(hba, GHC) | GHC_AE);
    uint32_t pi = rd(hba, PI);
    memset(h, 0, sizeof *h);
    h->vec = -1;
    for (int i = 0; i < 32 && sd_slot() >= 0; i++) {
        if (!(pi & (1u << i)))
            continue;
        volatile uint8_t *p = hba + 0x100 + 0x80 * i;
        uint32_t ssts = rd(p, P_SSTS);
        if ((ssts & 0xF) != 3 || ((ssts >> 8) & 0xF) != 1)
            continue;                   /* nothing there, or asleep */
        uint32_t sig = rd(p, P_SIG);
        if (sig == SIG_ATAPI) {
            kprintf("rainyday: ahci port %d: an ATAPI drive (left alone)\n", i);
            continue;
        }
        /* (all ones: no firmware started the port, as on ARM without one: the
           disk's signature comes once port_start lets its first FIS in) */
        if (sig != SIG_ATA && sig != 0xFFFFFFFFu)
            continue;
        int k = sd_slot();
        struct sd *s = &sds[k];
        memset(s, 0, (size_t)((uint8_t *)&s->list - (uint8_t *)s));
        s->hba = hba;
        s->port = p;
        if (!s->buf) {                  /* (a slot used before keeps its buffer) */
            uint64_t pa = frames_alloc_contig((uint64_t)AHCI_MAX_SECT * 512 / PAGE_SIZE, PAGE_SIZE);
            s->buf = pa ? P2V(pa) : s->bounce;
            s->max_sect = pa ? AHCI_MAX_SECT : BLK_MAX_SECTORS;
            uint64_t pa2 = pa ? frames_alloc_contig((uint64_t)AHCI_MAX_SECT * 512 / PAGE_SIZE, PAGE_SIZE) : 0;
            s->buf2 = pa2 ? P2V(pa2) : 0;
        }
        s->ra = RA_NONE;
        if (port_start(s) < 0 || rd(p, P_SIG) != SIG_ATA || identify(s) < 0) {
            kprintf("rainyday: ahci port %d: no answer\n", i);
            s->gone = 1;                /* (its slot free again; the handler passes it) */
            /* stopped, and pointed at nothing: its slot is the next disk's, and its interrupts
               would go unserved (0032) */
            wr(p, P_IE, 0);
            wr(p, P_CMD, rd(p, P_CMD) & ~(CMD_ST | CMD_FRE));
            wait_reg(p, P_CMD, CMD_CR | CMD_FR, 0, 500);
            wr(p, P_CLB, 0), wr(p, P_CLBU, 0), wr(p, P_FB, 0), wr(p, P_FBU, 0);
            wr(p, P_IS, 0xFFFFFFFFu);
            continue;
        }
        char name[8];
        ksnprintf(name, sizeof name, "sd%c", 'a' + k);
        struct blkdev *b = blk_add(name, DEV(SD_MAJOR, k * SD_MINORS), s->sectors, 0, sd_rw, s);
        if (b && s->max_sect > BLK_MAX_SECTORS)
            b->max_sectors = s->max_sect;
        if (!b)
            continue;
        s->blk = b;
        if (s->flush_cmd)
            b->flush = sd_flush;
        kprintf("rainyday: ahci %s at %d:%d.%d port %d, %llu MiB%s\n", name, d->bus, d->dev, d->fn, i,
                s->sectors / 2048, s->flush_cmd ? ", a write cache" : "");
        /* its link's power management, as the firmware left it: the
           controller's (CAP SALP 26, PxCMD ALPE 26 / ASP 27, PxSCTL IPM
           11:8 the states not allowed, PxSSTS IPM 11:8 now) and the
           disk's (HIPM word 76 bit 9; DIPM 78/79 bit 3, DevSleep bit 8) */
        kprintf("rainyday: ahci %s: link pm: cap salp %u, cmd alpe %u asp %u, sctl ipm %#x, "
                "ssts ipm %#x; disk hipm %u, dipm %u/%u, devsleep %u/%u\n", name,
                (rd(hba, CAP) >> 26) & 1, (rd(p, P_CMD) >> 26) & 1, (rd(p, P_CMD) >> 27) & 1,
                (rd(p, P_SCTL) >> 8) & 15, (rd(p, P_SSTS) >> 8) & 15, (s->sata_cap >> 9) & 1,
                (s->sata_sup >> 3) & 1, (s->sata_en >> 3) & 1, (s->sata_sup >> 8) & 1, (s->sata_en >> 8) & 1);
        h->disk[h->ndisk++] = k;
        if (k == nsd)
            nsd++;
    }
    if (!h->ndisk)
        return 0;
    h->pci = *d;
    h->regs = hba;
    int msi = pci_irq_vec(d, ahci_irq, &h->vec);
    wr(hba, GHC, rd(hba, GHC) | GHC_IE);
    for (int i = 0; i < h->ndisk; i++)
        sds[h->disk[i]].irq = 1;
    pci_claim(d, "ahci");
    pci_set_pm(d, hba_suspend, hba_resume, h);
    pci_set_release(d, hba_release, h);
    for (int i = 0; i < h->ndisk; i++)
        sds[h->disk[i]].blk->pm = h;
    kprintf("rainyday: ahci at %d:%d.%d: %s\n", d->bus, d->dev, d->fn, msi ? "MSI" : "its interrupt line");
    return h->ndisk;
}

/* a port's engines stopped, its interrupts off */
static void port_stop(struct sd *s)
{
    wr(s->port, P_IE, 0);
    wr(s->port, P_CMD, rd(s->port, P_CMD) & ~CMD_ST);
    wait_reg(s->port, P_CMD, CMD_CR, 0, 500);
    wr(s->port, P_CMD, rd(s->port, P_CMD) & ~CMD_FRE);
    wait_reg(s->port, P_CMD, CMD_FR, 0, 500);
}

/* let go (an eject, sysfs's unbind; in the deferred work, where nothing
   may sleep): each disk's write cache flushed when no command is under
   way (polled), its port stopped (no more DMA), a command under way
   failed (its sleeper woken), the disk gone (a filesystem still mounted
   on it reading EIO); the controller's interrupts off, its vector freed */
static int hba_release(void *arg)
{
    struct hba *h = arg;
    for (int i = 0; i < h->ndisk; i++) {
        struct sd *s = &sds[h->disk[i]];
        if (!s->busy && s->flush_cmd && s->blk && s->blk->unflushed) {
            s->busy = 1;
            int irq = s->irq;
            s->irq = 0;                 /* (polled: no process may be here) */
            ra_settle(s);
            command(s, s->flush_cmd, 0, 0, 0, 0);
            s->irq = irq;
            s->busy = 0;
        }
        port_stop(s);
        s->gone = 1;
        s->ra = RA_NONE;                /* (a read ahead in flight: stopped with the port) */
    }
    wr(h->regs, GHC, rd(h->regs, GHC) & ~GHC_IE);
    pci_irq_off(&h->pci, h->vec);
    pci_write32(&h->pci, 0x04, pci_read32(&h->pci, 0x04) & 0xFFF8u);
    h->gone = 1;
    kprintf("rainyday: ahci at %d:%d.%d: let go\n", h->pci.bus, h->pci.dev, h->pci.fn);
    for (int i = 0; i < h->ndisk; i++) {
        struct sd *s = &sds[h->disk[i]];
        if (s->blk)
            blk_remove(s->blk);
        s->blk = 0;
        wakeup(&s->done_chan);
        wakeup(&s->busy);
    }
    return 0;
}

/* a controller record: a free one, or one let go */
static struct hba *hba_slot(void)
{
    for (int i = 0; i < nhba; i++)
        if (hbas[i].gone)
            return &hbas[i];
    return nhba < NHBA ? &hbas[nhba++] : 0;
}

/* an AHCI controller hot-added: its disks' partitions read, their nodes made */
static int hot_probe(const struct pci_dev *d)
{
    if (pci_read32(d, 0x08) >> 8 != 0x010601)
        return -1;
    struct hba *h = hba_slot();
    if (!h)
        return -1;
    if (controller(d, h) <= 0) {
        h->gone = 1;                    /* (the record free again) */
        return -1;
    }
    for (int i = 0; i < h->ndisk; i++)
        blk_hot_add(sds[h->disk[i]].blk);
    return 0;
}

/* suspend to RAM: each disk's command under way finished, none after (held
   busy until the wake), its write cache written out (a drive may lose its
   power), its port stopped; the controller's interrupts off */
static void hba_suspend(void *arg)
{
    struct hba *h = arg;
    for (int i = 0; i < h->ndisk; i++) {
        struct sd *s = &sds[h->disk[i]];
        while (s->busy)
            sleep_nointr(&s->busy);
        s->busy = 1;
        ra_settle(s);
        s->ra = RA_NONE;
        if (s->flush_cmd && command(s, s->flush_cmd, 0, 0, 0, 0) < 0)
            kprintf("rainyday: ahci: a cache flush before the suspend failed\n");
        port_stop(s);
    }
    wr(h->regs, GHC, rd(h->regs, GHC) & ~GHC_IE);
}

/* after the wake: AHCI on again, each port's link up (a COMRESET if it
   does not come by itself), its engine given its memory again, then the
   interrupts; the disks let go */
static void hba_resume(void *arg)
{
    struct hba *h = arg;
    pci_enable_mem_and_dma(&h->pci);
    wr(h->regs, GHC, rd(h->regs, GHC) | GHC_AE);
    for (int i = 0; i < h->ndisk; i++) {
        struct sd *s = &sds[h->disk[i]];
        volatile uint8_t *p = s->port;
        wr(p, P_CMD, rd(p, P_CMD) | CMD_SUD | CMD_POD);
        if (wait_reg(p, P_SSTS, 0xF, 3, 1000) < 0) {
            wr(p, P_SCTL, (rd(p, P_SCTL) & ~0xFu) | 1);
            for (uint64_t until = clock_ns() + 2000000; clock_ns() < until; )
                cpu_relax();
            wr(p, P_SCTL, rd(p, P_SCTL) & ~0xFu);
            wait_reg(p, P_SSTS, 0xF, 3, 1000);
        }
        if ((rd(p, P_SSTS) & 0xF) != 3 || port_start(s) < 0)
            kprintf("rainyday: ahci sd%c: not back after the wake\n", 'a' + h->disk[i]);
    }
    wr(h->regs, HBA_IS, rd(h->regs, HBA_IS));
    wr(h->regs, GHC, rd(h->regs, GHC) | GHC_IE);
    for (int i = 0; i < h->ndisk; i++) {
        sds[h->disk[i]].busy = 0;
        wakeup(&sds[h->disk[i]].busy);
    }
}

/* every AHCI controller (class 01, subclass 06, interface 01) */
int ahci_init(void)
{
    struct pci_dev d;
    pci_hot_driver(hot_probe);
    for (int i = 0; pci_find_class(0x010601, i, &d) == 0; i++) {
        struct hba *h = hba_slot();
        if (h && controller(&d, h) <= 0)
            h->gone = 1;                /* (no disks: the record free again) */
    }
    return nsd;
}

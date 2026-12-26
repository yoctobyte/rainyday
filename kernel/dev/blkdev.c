/* Rainyday: a block device as a file, /dev/vda or /dev/vda1: reads and writes at any byte
   offset (whole sectors underneath), and the ioctls fdisk, mkfs and
   blockdev ask. A mounted filesystem's cached blocks stay coherent: its
   dirty blocks go out before a raw read, and a raw write makes the cache
   forget the blocks it covered. */
#include <stdint.h>
#include "../uabi.h"
#include "blk.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#include "../proc.h"
#include "../uaccess.h"
#include "../fs.h"
#include "../mm/swap.h"

#define SECTOR 512

uint64_t blkdev_size(struct blkdev *d)
{
    return d ? d->sectors * SECTOR : 0;
}

long blkdev_rw(struct blkdev *d, uint64_t off, void *buf, uint64_t n, int write)
{
    uint64_t size = blkdev_size(d);
    if (write && d->readonly)
        return -EROFS;
    if (off >= size)
        return write && n ? -ENOSPC : 0;
    if (n > size - off)
        n = size - off;
    if (n == 0)
        return 0;
    bsync_dev(d);                       /* the filesystem's writes first */
    uint32_t most = blk_max(d);         /* (AHCI: 512 KiB a request; most others 64) */
    if (!write && off % SECTOR == 0 && n % SECTOR == 0) {
        /* a read of whole sectors: straight into buf (a kernel buffer:
           the driver copies its DMA buffer there), no bounce of our own */
        uint64_t done = 0;
        while (done < n) {
            uint64_t left = (n - done) / SECTOR;
            uint32_t nsect = left < most ? (uint32_t)left : most;
            if (blk_io(d, (off + done) / SECTOR, (uint8_t *)buf + done, nsect, 0) < 0)
                return done ? (long)done : -EIO;
            done += (uint64_t)nsect * SECTOR;
        }
        return (long)done;
    }
    if ((uint64_t)most * SECTOR > n + 2 * SECTOR)
        most = (uint32_t)((n + 2 * SECTOR - 1) / SECTOR);  /* (no bigger than this call: its bounce
                                                               is allocated per call) */
    uint8_t *bounce = kmalloc((uint64_t)most * SECTOR);
    if (!bounce)
        return -ENOMEM;
    uint64_t done = 0;
    long err = 0;
    while (done < n) {
        uint64_t pos = off + done, sector = pos / SECTOR, in = pos % SECTOR;
        uint64_t chunk = (uint64_t)most * SECTOR - in;
        if (chunk > n - done)
            chunk = n - done;
        uint32_t nsect = (uint32_t)((in + chunk + SECTOR - 1) / SECTOR);
        /* a partial sector is read, changed and written back */
        int partial = in || (in + chunk) % SECTOR;
        if ((!write || partial) && blk_io(d, sector, bounce, nsect, 0) < 0) {
            err = -EIO;
            break;
        }
        if (write) {
            memcpy(bounce + in, (const uint8_t *)buf + done, chunk);
            if (blk_io(d, sector, bounce, nsect, 1) < 0) {
                err = -EIO;
                break;
            }
            bcache_forget(d, sector, nsect);
        } else {
            memcpy((uint8_t *)buf + done, bounce + in, chunk);
        }
        done += chunk;
    }
    kfree(bounce);
    return done ? (long)done : err;
}

/* A block device file's small reads and writes go through the block
   cache, as Linux's page cache over a block device: a FUSE filesystem's
   server (fuse-exfat, ntfs-3g) writes a cluster at a time with its FAT or
   bitmap between, each a command to a USB stick otherwise (0126: exFAT
   16 MiB in 25 s, Alpine 2). Written out by fsync, sync, the last close,
   BLKFLSBUF, or when the cache needs the buffer. Large I/O (RAW_CACHED or
   more), O_DIRECT, and a disk with a filesystem mounted from another of
   its devices, or with another device's blocks cached, go around it as
   before (written through, the cache's copies forgotten), so no two
   devices' buffers of one disk ever hold the same sectors. */
#define RAW_BSIZE  4096
#define RAW_CACHED (64 * 1024)

static long cached_rw(struct blkdev *d, uint64_t off, uint8_t *buf, uint64_t n, int write)
{
    uint32_t bs = d->bsize;
    uint64_t done = 0;
    while (done < n) {
        uint64_t pos = off + done, bno = pos / bs, in = pos % bs, chunk = bs - in;
        if (chunk > n - done)
            chunk = n - done;
        struct buf *b = write && in == 0 && chunk == bs ? bget_whole(d, bno) : bread(d, bno);
        if (!b)
            return done ? (long)done : -EIO;
        if (write) {
            memcpy(b->data + in, buf + done, chunk);
            bdirty(b);
        } else {
            memcpy(buf + done, b->data + in, chunk);
        }
        brelse(b);
        done += chunk;
    }
    return (long)done;
}

long blkdev_file_rw(struct blkdev *d, uint64_t off, void *buf, uint64_t n, int write, int direct)
{
    uint64_t size = blkdev_size(d);
    if (direct || n >= RAW_CACHED || (write && d->readonly) || off >= size || n > size - off || !n ||
        d->disk->ncached != d->nmine || ext2_on_disk(d->disk, d))
        return blkdev_rw(d, off, buf, n, write);
    if (!d->bsize && bcache_init(d, RAW_BSIZE) < 0)
        return blkdev_rw(d, off, buf, n, write);
    uint64_t whole = size / d->bsize * d->bsize;        /* (a last part block: around the cache) */
    if (off + n > whole)
        return blkdev_rw(d, off, buf, n, write);
    return cached_rw(d, off, buf, n, write);
}

/* ioctl numbers (Linux, x86-64) */
#define HDIO_GETGEO   0x0301
#define BLKROGET      0x125E
#define BLKRRPART     0x125F
#define BLKGETSIZE    0x1260
#define BLKFLSBUF     0x1261
#define BLKSSZGET     0x1268
#define BLKIOMIN      0x1278
#define BLKIOOPT      0x1279
#define BLKALIGNOFF   0x127A
#define BLKPBSZGET    0x127B
#define BLKDISCARDZEROES 0x127C
#define BLKDISCARD    0x1277            /* (u64 start, len: bytes) */
#define BLKSECDISCARD 0x127D
#define BLKGETSIZE64  (0x80001272u | UWORD << 16)     /* (_IOR(0x12, 114, size_t): the program's size_t) */
#define BLKPG         0x1269

/* BLKDISCARD (the file open for writing: syscall.c looks): bytes
   [start, start + len), in whole logical blocks; not while a filesystem or
   swap uses the device (as Linux's exclusive holders) */
long blkdev_discard(struct blkdev *d, unsigned long arg)
{
    uint64_t r[2];
    if (!d)
        return -ENXIO;
    if (copy_from_user(r, arg, sizeof r) < 0)
        return -EFAULT;
    uint64_t bs = blk_lbsize(d), size = blkdev_size(d);
    if (r[0] % bs || r[1] % bs || r[0] > size || r[1] > size - r[0])
        return -EINVAL;
    if (mount_uses(d) || swap_holds(d) || (!d->partno && blk_parts_held(d)))
        return -EBUSY;
    if (!r[1])
        return 0;
    long e = bsync_dev(d);              /* (what is cached of it written first, then forgotten) */
    if (e < 0)
        return e;
    bcache_forget(d, r[0] / SECTOR, r[1] / SECTOR);
    return blk_discard(d, r[0] / SECTOR, r[1] / SECTOR);
}

long blkdev_ioctl(struct blkdev *d, uint64_t req, unsigned long arg)
{
    long lr = loop_ioctl(d, req, arg);
    if (lr != -ENOTTY)
        return lr;
    if ((lr = nbd_ioctl(d, req, arg)) != -ENOTTY)
        return lr;
    if (d->disk && d->disk->ioctl && (lr = d->disk->ioctl(d->disk, req, arg)) != -ENOTTY)
        return lr;                      /* (a CD's: CDROM_DRIVE_STATUS, CDROMEJECT ...) */
    uint64_t size = blkdev_size(d);
    uint64_t u64;
    int i;
    switch (req) {
    case BLKGETSIZE64:
        u64 = size;
        return put_user(u64, arg);
    case BLKGETSIZE: {                  /* (an unsigned long) */
        char w[UWORD];
        put_word(w, size / SECTOR);
        return copy_to_user(arg, w, UWORD);
    }
    case BLKSSZGET:
    case BLKPBSZGET:
    case BLKIOMIN:
        i = (int)blk_lbsize(d);         /* (a loop's may be set: LOOP_SET_BLOCK_SIZE) */
        return put_user(i, arg);
    case BLKIOOPT:
    case BLKALIGNOFF:
    case BLKDISCARDZEROES:
        i = 0;
        return put_user(i, arg);
    case BLKROGET:
        i = d->readonly;
        return put_user(i, arg);
    case BLKSECDISCARD:                 /* (erased for good: no disk here says it can) */
        return -EOPNOTSUPP;
    case BLKFLSBUF:
        return bsync_dev(d);
    case BLKRRPART:
        return blk_rescan(d);
    case BLKPG:
        return blk_pg(d, arg);
    case HDIO_GETGEO: {                 /* a made-up but consistent geometry */
        /* struct hd_geometry { u8 heads, sectors; u16 cylinders; unsigned long start; } */
        uint8_t g[2 * UWORD];
        memset(g, 0, sizeof g);
        uint64_t cyl = size / SECTOR / (255 * 63);
        uint16_t c16 = (uint16_t)(cyl > 0xFFFF ? 0xFFFF : cyl);
        g[0] = 255;
        g[1] = 63;
        memcpy(g + 2, &c16, 2);
        put_word(g + UWORD, d->start);
        return copy_to_user(arg, g, sizeof g);
    }
    }
    return -ENOTTY;
}

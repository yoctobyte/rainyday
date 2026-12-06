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
#define BLKGETSIZE64  0x80081272

long blkdev_ioctl(struct blkdev *d, uint64_t req, unsigned long arg)
{
    long lr = loop_ioctl(d, req, arg);
    if (lr != -ENOTTY)
        return lr;
    if ((lr = nbd_ioctl(d, req, arg)) != -ENOTTY)
        return lr;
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
        i = SECTOR;
        return put_user(i, arg);
    case BLKIOOPT:
    case BLKALIGNOFF:
    case BLKDISCARDZEROES:
        i = 0;
        return put_user(i, arg);
    case BLKROGET:
        i = d->readonly;
        return put_user(i, arg);
    case BLKFLSBUF:
        return bsync_dev(d);
    case BLKRRPART:
        return blk_rescan(d);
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

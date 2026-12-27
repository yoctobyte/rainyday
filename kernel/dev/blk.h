/* Rainyday: block devices (blk.c), the virtio disks (virtio_blk.c), the
   block cache (bcache.c) and a block device as a file (blkdev.c). */
#ifndef RAINYDAY_BLK_H
#define RAINYDAY_BLK_H

#include <stdint.h>
#include "config.h"

#define BLK_MAX_SECTORS 128             /* 64 KiB per request: what every disk takes (some more: max_sectors) */
#define BLK_RAW_MAX     (1u << 20)      /* a block device read or written as a file: the most per call */
#define VD_MAJOR        254             /* vda, vdb, ...: 16 minors each */
#define VD_MINORS       16
#define LOOP_MAJOR      7               /* loop0 .. loop7 (dev/loop.c) */
#define BLKEXT_MAJOR    259             /* partitions of a disk with no minors for them (a loop's), as Linux's */
#define DEV_LOOP_CONTROL DEV(10, 237)
#define NBLKDEV         64

/* a disk, or a part of one (a partition): sectors of 512 bytes */
struct blkdev {
    char name[16];                      /* vda, vda1, loop0 */
    uint32_t rdev;
    uint64_t start, sectors;            /* a partition: where it is on its disk */
    int readonly;
    int partno;                         /* 0: a whole disk */
    struct blkdev *disk;                /* the whole disk (itself, for one) */
    /* the disk's own transfer: nsect (1..BLK_MAX_SECTORS) sectors at sector */
    int (*rw)(struct blkdev *disk, uint64_t sector, void *buf, uint32_t nsect, int write);
    void *priv;                         /* the driver's */
    /* the disk's own: what it holds in a volatile write cache to the
       medium (0: none, or no cache); unflushed: written since */
    int (*flush)(struct blkdev *disk);
    int unflushed;
    uint32_t bsize;                     /* the cache's block size for it (bcache_init) */
    uint64_t last_read;                 /* the cache's: the block after the last read from the disk (read ahead) */
    int gone;                           /* its disk was removed: its I/O fails (EIO), its slot never reused */
    void *pm;                           /* its driver's suspend argument (pci_set_pm's): hibernation keeps it going */
    uint32_t max_sectors;               /* the disk's most in one transfer (0: BLK_MAX_SECTORS) */
    uint64_t ncached;                   /* the disk's: the cache's valid buffers of it (bcache.c) */
    uint64_t nmine;                     /* this device's own of them (a partition's, or the disk's alone) */
    uint32_t part_rdev;                 /* the disk's: partition n is part_rdev + n (0: rdev + n) */
    int noparts;                        /* the disk's: no partitions (a loop without LO_FLAGS_PARTSCAN) */
    int opens;                          /* descriptors of this device open */
    uint32_t lbsize;                    /* the disk's logical block size (0: 512): a loop's LOOP_SET_BLOCK_SIZE */
    /* the disk's driver's, optional: at each open (a removable medium looked
       at: its size again, the cache dropped after a change; <0 refuses it),
       and its own ioctls (-ENOTTY: not one of them) */
    int (*open)(struct blkdev *disk, int flags);
    long (*ioctl)(struct blkdev *disk, uint64_t req, unsigned long arg);
    /* the disk's driver's, optional (0222): nsect sectors at
       sector hold nothing any more (TRIM, UNMAP, Deallocate); what they
       read after is the disk's (zeroes, or the old data). discard_max:
       the most sectors in one call (0: any); discard_gran: the disk's
       unit (sectors; 0: one) */
    int (*discard)(struct blkdev *disk, uint64_t sector, uint64_t nsect);
    uint64_t discard_max;
    uint32_t discard_gran;
};

/* d's logical block size: its disk's (512 unless set) */
static inline uint32_t blk_lbsize(const struct blkdev *d)
{
    return d->disk && d->disk->lbsize ? d->disk->lbsize : 512;
}

/* the most sectors one blk_io of d may move (its disk's) */
static inline uint32_t blk_max(const struct blkdev *d)
{
    return d->disk && d->disk->max_sectors > BLK_MAX_SECTORS ? d->disk->max_sectors : BLK_MAX_SECTORS;
}

struct blkdev *blk_add(const char *name, uint32_t rdev, uint64_t sectors, int readonly,
                       int (*rw)(struct blkdev *, uint64_t, void *, uint32_t, int), void *priv);
struct blkdev *blk_add_part(struct blkdev *disk, int partno, uint64_t start, uint64_t sectors);
struct blkdev *blk_find(uint32_t rdev);         /* 0: none */
struct blkdev *blk_named(const char *name);     /* "vda" or "/dev/vda"; 0: none */
struct blkdev *blk_nth(int i);                  /* in the order added; 0 past the last */
struct blkdev *blk_by_uuid(const char *uuid);   /* the one with that ext2/3/4 UUID; 0: none */
int blk_io(struct blkdev *d, uint64_t sector, void *buf, uint32_t nsect, int write);
int blk_flush_all(int shutdown);                /* each disk written to since (shutdown: each, said): its cache to the medium */
#ifdef CONFIG_VIRTIO
int virtio_blk_init(void);                      /* the disks found: vda, vdb, ... */
#else
static inline int virtio_blk_init(void) { return 0; }
#endif
#ifdef CONFIG_AHCI
int ahci_init(void);                            /* the SATA disks found: sda, sdb, ... */
extern int ahci_stats;                          /* (main.c: ahci.stats=1) */
#else
static inline int ahci_init(void) { return 0; }
#endif
#ifdef CONFIG_NVME
int nvme_init(void);                            /* the NVMe namespaces found: nvme0n1, ... */
void nvme_shutdown(void);                       /* power off or restart: each controller told */
#else
static inline int nvme_init(void) { return 0; }
static inline void nvme_shutdown(void) { }
#endif
#ifdef CONFIG_SDHCI
int sdhci_init(void);                           /* the SD card in the slot: mmcblk0 */
void sdhci_resume(void);
#else
static inline int sdhci_init(void) { return 0; }
static inline void sdhci_resume(void) { }
#endif
void blk_scan_all(void);                        /* at boot: partitions, and /dev nodes */
void blk_publish(struct blkdev *d);             /* its /dev node */
int blk_rescan(struct blkdev *disk);            /* BLKRRPART */
int blk_parts_held(struct blkdev *disk);
/* d's sectors [sector, sector + nsect) hold nothing (blk.c): whole
   granules of it only, never a sector outside; -EOPNOTSUPP when the disk
   cannot be told */
int blk_discard(struct blkdev *d, uint64_t sector, uint64_t nsect);        /* one of its partitions open or mounted */
void blk_drop_parts(struct blkdev *disk);       /* its partitions gone, held or not (a loop let go) */
long blk_pg(struct blkdev *disk, unsigned long arg);   /* BLKPG: a partition added, removed or resized */
void blk_hot_add(struct blkdev *disk);          /* a disk added after boot: its partitions, the nodes */
void blk_remove(struct blkdev *disk);           /* the disk went: it and its partitions gone, their nodes */
int mount_uses(struct blkdev *d);               /* (fs/mount.c) a filesystem on it is mounted */
void loop_init(void);
long loop_ioctl(struct blkdev *d, uint64_t req, unsigned long arg);     /* -ENOTTY: not a loop's */
long loop_ctl_ioctl(uint64_t req, uint64_t arg);                  /* /dev/loop-control */
void loop_open(struct blkdev *d, int delta);    /* a descriptor of it opened (1) or closed (-1) */
void loop_released(struct blkdev *d);           /* unmounted: autoclear */
const char *loop_backing(struct blkdev *d);     /* its file's name, or 0 */
int loop_value(struct blkdev *d, int what, uint64_t *v);    /* 0 autoclear, 1 offset, 2 sizelimit, 3 dio; -1 unbound */
#ifdef CONFIG_NBD
void nbd_init(void);                            /* nbd0 .. nbd3, empty (dev/nbd.c) */
long nbd_ioctl(struct blkdev *d, uint64_t req, unsigned long arg);      /* -ENOTTY: not an nbd's */
#else
static inline void nbd_init(void) {}
static inline long nbd_ioctl(struct blkdev *d, uint64_t req, unsigned long arg)
{
    (void)d, (void)req, (void)arg;
    return -25;                         /* -ENOTTY: not an nbd's */
}
#endif

/* the cache: blocks of each device's size (a power of two, 512..4096),
   pinned while held */
struct buf {
    struct blkdev *dev;
    uint64_t blockno;
    int refs, valid, dirty;
    int io, iowait;                     /* being read or written (its reader or writer holds a ref); others wait for that */
    uint32_t seq;                       /* counts bdirty: a change made while it is written keeps it dirty */
    uint64_t dirtied;                   /* the tick it went dirty (bdflush writes it 30 s on) */
    uint8_t *data;
    struct buf *hnext;                  /* hash chain */
    struct buf *prev, *next;            /* LRU, most recent first */
};

int bcache_init(struct blkdev *d, uint32_t block_size);
struct buf *bread(struct blkdev *d, uint64_t blockno);      /* pinned; 0 on an I/O error */
struct buf *bget_zero(struct blkdev *d, uint64_t blockno);  /* pinned, zeroed, not read */
struct buf *bget_whole(struct blkdev *d, uint64_t blockno); /* pinned, not read: to be overwritten whole */
void bdirty(struct buf *b);
int bwrite_held(struct buf *b);
void brelse(struct buf *b);
int bsync(void);                        /* write every dirty block */
int bsync_dev(struct blkdev *d);        /* d's, and those of what shares its disk */
void bcache_forget(struct blkdev *d, uint64_t sector, uint64_t n);
void bcache_drop_disk(struct blkdev *d);   /* all of its disk's blocks written and forgotten, held ones waited for (may sleep) */
void bcache_drop_idle(void);            /* every clean block no one holds forgotten (hibernation) */
int bcache_nbuf(void);
void *bcache_empty_data(int i);         /* buffer i's data when it holds nothing (no block, no holder), else 0 */

/* a block device as a file (/dev/vda): blkdev.c */
long blkdev_rw(struct blkdev *d, uint64_t off, void *buf, uint64_t n, int write);
/* the same from a block device file: small I/O through the block cache
   (direct: O_DIRECT, always around it) */
long blkdev_file_rw(struct blkdev *d, uint64_t off, void *buf, uint64_t n, int write, int direct);
long blkdev_ioctl(struct blkdev *d, uint64_t req, unsigned long arg);
long blkdev_discard(struct blkdev *d, unsigned long arg);   /* BLKDISCARD */
uint64_t blkdev_size(struct blkdev *d);

#endif

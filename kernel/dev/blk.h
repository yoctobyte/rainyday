/* Gibux: the block device (virtio_blk.c) and the block cache (bcache.c). */
#ifndef GIBUX_BLK_H
#define GIBUX_BLK_H

#include <stdint.h>

#define BLK_MAX_SECTORS 128             /* 64 KiB per request */

int blk_init(void);
int blk_present(void);
int blk_readonly(void);
uint64_t blk_sectors(void);
int blk_rw(uint64_t sector, void *buf, uint32_t nsect, int write);

/* the cache: blocks of one size (a power of two, 512..4096), pinned
   while held */
struct buf {
    uint64_t blockno;
    int refs, valid, dirty;
    uint8_t *data;
    struct buf *hnext;                  /* hash chain */
    struct buf *prev, *next;            /* LRU, most recent first */
};

int bcache_init(uint32_t block_size);
struct buf *bread(uint64_t blockno);    /* pinned; 0 on an I/O error */
struct buf *bget_zero(uint64_t blockno);   /* pinned, zeroed, not read */
void bdirty(struct buf *b);
void brelse(struct buf *b);
int bsync(void);                        /* write every dirty block */
void bcache_forget(uint64_t sector, uint64_t n);
/* the block device as a file (/dev/vda): blkdev.c */
long blkdev_rw(uint64_t off, void *buf, uint64_t n, int write);
long blkdev_ioctl(uint64_t req, uint64_t arg);
uint64_t blkdev_size(void);

#endif

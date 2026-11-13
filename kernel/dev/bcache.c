/* Gibux: the block cache. Blocks of each block device (of the size set
   for it, at most a page), found through a hash, recycled least recently used first. Writes stay
   in the cache until bsync (sync, umount, power off) or until the block
   is recycled. A block is pinned (refs) while a caller holds it, since
   reading another block may sleep and let others in. */
#include <stdint.h>
#include "blk.h"
#include "../proc.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"

#define NBUF   2048
#define NHASH  512

#define BMAX   4096                     /* the largest block */

static struct buf bufs[NBUF];
static struct buf *hash[NHASH];
static struct buf lru;                  /* the list head: lru.next is the most recent */
static uint8_t *pool;

static uint32_t spb(struct blkdev *d)   /* sectors per block */
{
    return d->bsize / 512;
}

static unsigned slot(struct blkdev *d, uint64_t blockno)
{
    return (unsigned)((blockno + d->rdev * 31u) % NHASH);
}

static void forget(struct buf *b);

/* d's blocks are block_size bytes from now on (its cached ones, of another
   size, are written and forgotten) */
int bcache_init(struct blkdev *d, uint32_t block_size)
{
    if (block_size < 512 || block_size > BMAX || (block_size & (block_size - 1)))
        return -EINVAL;
    if (!pool) {
        pool = kmalloc((uint64_t)NBUF * BMAX);
        if (!pool)
            return -ENOMEM;
        lru.next = lru.prev = &lru;
        for (int i = 0; i < NBUF; i++) {
            struct buf *b = &bufs[i];
            memset(b, 0, sizeof *b);
            b->data = pool + (uint64_t)i * BMAX;
            b->next = lru.next;
            b->prev = &lru;
            lru.next->prev = b;
            lru.next = b;
        }
    }
    if (block_size == d->bsize)
        return 0;
    if (d->bsize) {
        bsync_dev(d);
        for (int i = 0; i < NBUF; i++)
            if (bufs[i].dev == d && bufs[i].refs)
                return -EBUSY;
        for (int i = 0; i < NBUF; i++)
            if (bufs[i].dev == d)
                forget(&bufs[i]);
    }
    d->bsize = block_size;
    return 0;
}

static void lru_front(struct buf *b)
{
    b->prev->next = b->next;
    b->next->prev = b->prev;
    b->next = lru.next;
    b->prev = &lru;
    lru.next->prev = b;
    lru.next = b;
}

static void unhash(struct buf *b)
{
    for (struct buf **pp = &hash[slot(b->dev, b->blockno)]; *pp; pp = &(*pp)->hnext)
        if (*pp == b) {
            *pp = b->hnext;
            return;
        }
}

/* an unpinned buffer: no longer d's block */
static void forget(struct buf *b)
{
    if (b->valid)
        unhash(b);
    b->valid = b->dirty = 0;
    b->dev = 0;
}

static int bwrite(struct buf *b)
{
    uint32_t n = spb(b->dev);
    int r = blk_io(b->dev, b->blockno * n, b->data, n, 1);
    if (r == 0)
        b->dirty = 0;
    return r;
}

/* the cached block, or a recycled buffer for it (not yet read) */
static struct buf *bget(struct blkdev *d, uint64_t blockno)
{
    for (;;) {
        for (struct buf *b = hash[slot(d, blockno)]; b; b = b->hnext)
            if (b->dev == d && b->blockno == blockno && (b->valid || b->refs)) {
                b->refs++;
                lru_front(b);
                return b;
            }
        /* recycle the least recently used unpinned buffer */
        struct buf *v = 0;
        for (struct buf *b = lru.prev; b != &lru; b = b->prev)
            if (b->refs == 0) {
                v = b;
                break;
            }
        if (!v)
            return 0;
        if (v->dirty) {
            v->refs++;                  /* writing may sleep */
            bwrite(v);
            v->refs--;
            continue;                   /* the world may have changed */
        }
        if (v->valid)
            unhash(v);
        v->valid = 0;
        v->dev = d;
        v->blockno = blockno;
        v->refs = 1;
        v->hnext = hash[slot(d, blockno)];
        hash[slot(d, blockno)] = v;
        lru_front(v);
        return v;
    }
}

struct buf *bread(struct blkdev *d, uint64_t blockno)
{
    if (!pool || !d->bsize)
        return 0;
    struct buf *b = bget(d, blockno);
    if (!b)
        return 0;
    if (!b->valid) {
        if (blk_io(d, blockno * spb(d), b->data, spb(d), 0) < 0) {
            unhash(b);
            b->refs--;
            return 0;
        }
        b->valid = 1;
    }
    return b;
}

struct buf *bget_zero(struct blkdev *d, uint64_t blockno)
{
    if (!pool || !d->bsize)
        return 0;
    struct buf *b = bget(d, blockno);
    if (!b)
        return 0;
    memset(b->data, 0, d->bsize);
    b->valid = 1;
    b->dirty = 1;
    return b;
}

void bdirty(struct buf *b)
{
    b->dirty = 1;
}

void brelse(struct buf *b)
{
    if (b && b->refs > 0)
        b->refs--;
}

/* d's sectors [sector, sector + n) were written around the cache: forget
   the cached copies, through any device on the same disk (the raw block
   device, mkfs and dd) */
void bcache_forget(struct blkdev *d, uint64_t sector, uint64_t n)
{
    if (!pool)
        return;
    uint64_t lo = d->start + sector, hi = lo + n;       /* on the disk */
    for (int i = 0; i < NBUF; i++) {
        struct buf *b = &bufs[i];
        if (!b->valid || b->dev->disk != d->disk)
            continue;
        uint64_t first = b->dev->start + b->blockno * spb(b->dev);
        if (first + spb(b->dev) <= lo || first >= hi)
            continue;
        if (b->refs == 0)
            forget(b);
    }
}

static int sync_some(struct blkdev *disk)
{
    int err = 0;
    if (!pool)
        return 0;
    for (int i = 0; i < NBUF; i++) {
        struct buf *b = &bufs[i];
        if (b->valid && b->dirty && (!disk || b->dev->disk == disk)) {
            b->refs++;
            if (bwrite(b) < 0)
                err = -EIO;
            b->refs--;
        }
    }
    return err;
}

int bsync(void)
{
    return sync_some(0);
}

int bsync_dev(struct blkdev *d)
{
    return sync_some(d->disk);
}

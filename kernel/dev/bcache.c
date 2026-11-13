/* Gibux: the block cache. Fixed-size blocks of the one block device,
   found through a hash, recycled least recently used first. Writes stay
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

static struct buf bufs[NBUF];
static struct buf *hash[NHASH];
static struct buf lru;                  /* the list head: lru.next is the most recent */
static uint32_t bsize, spb;             /* block size, sectors per block */
static uint8_t *pool;

int bcache_init(uint32_t block_size)
{
    if (block_size < 512 || block_size > 4096 || (block_size & (block_size - 1)))
        return -EINVAL;
    if (pool) {
        if (block_size == bsize)
            return 0;
        bsync();
        for (int i = 0; i < NBUF; i++)
            if (bufs[i].refs)
                return -EBUSY;
        kfree(pool);
        pool = 0;
    }
    pool = kmalloc((uint64_t)NBUF * block_size);
    if (!pool)
        return -ENOMEM;
    bsize = block_size;
    spb = block_size / 512;
    memset(hash, 0, sizeof hash);
    lru.next = lru.prev = &lru;
    for (int i = 0; i < NBUF; i++) {
        struct buf *b = &bufs[i];
        memset(b, 0, sizeof *b);
        b->data = pool + (uint64_t)i * block_size;
        b->next = lru.next;
        b->prev = &lru;
        lru.next->prev = b;
        lru.next = b;
    }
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
    for (struct buf **pp = &hash[b->blockno % NHASH]; *pp; pp = &(*pp)->hnext)
        if (*pp == b) {
            *pp = b->hnext;
            return;
        }
}

static int bwrite(struct buf *b)
{
    int r = blk_rw(b->blockno * spb, b->data, spb, 1);
    if (r == 0)
        b->dirty = 0;
    return r;
}

/* the cached block, or a recycled buffer for it (not yet read) */
static struct buf *bget(uint64_t blockno)
{
    for (;;) {
        for (struct buf *b = hash[blockno % NHASH]; b; b = b->hnext)
            if (b->blockno == blockno && (b->valid || b->refs)) {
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
        v->blockno = blockno;
        v->refs = 1;
        v->hnext = hash[blockno % NHASH];
        hash[blockno % NHASH] = v;
        lru_front(v);
        return v;
    }
}

struct buf *bread(uint64_t blockno)
{
    if (!pool)
        return 0;
    struct buf *b = bget(blockno);
    if (!b)
        return 0;
    if (!b->valid) {
        if (blk_rw(blockno * spb, b->data, spb, 0) < 0) {
            unhash(b);
            b->refs--;
            return 0;
        }
        b->valid = 1;
    }
    return b;
}

struct buf *bget_zero(uint64_t blockno)
{
    if (!pool)
        return 0;
    struct buf *b = bget(blockno);
    if (!b)
        return 0;
    memset(b->data, 0, bsize);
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

/* the device's sectors [sector, sector + n) were written around the
   cache: forget the cached copies (the raw block device, mkfs and dd) */
void bcache_forget(uint64_t sector, uint64_t n)
{
    if (!pool)
        return;
    for (int i = 0; i < NBUF; i++) {
        struct buf *b = &bufs[i];
        uint64_t first = b->blockno * spb;
        if (!b->valid || first + spb <= sector || first >= sector + n)
            continue;
        if (b->refs == 0) {
            unhash(b);
            b->valid = b->dirty = 0;
        }
    }
}

int bsync(void)
{
    int err = 0;
    if (!pool)
        return 0;
    for (int i = 0; i < NBUF; i++) {
        struct buf *b = &bufs[i];
        if (b->valid && b->dirty) {
            b->refs++;
            if (bwrite(b) < 0)
                err = -EIO;
            b->refs--;
        }
    }
    return err;
}

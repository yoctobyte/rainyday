/* Rainyday: the block cache. Blocks of each block device (of the size set
   for it, at most a page), found through a hash, recycled least recently
   used first. Writes stay in the cache until bsync (sync, umount, power
   off) or until the block is recycled. A block is pinned (refs) while a
   caller holds it, since reading another block may sleep and let others in.
   One request at a time for a block (io): a second reader of a block being
   read waits, as its own read would land over what the first did with the
   block meanwhile; a second writer waits too, so that a sync ends when the
   block is on the disk, and an older copy never lands after a newer.

   The disk sees few, large requests: a dirty block goes out together with
   the dirty blocks next to it (up to RUN blocks, or the disk's most in one
   request: 512 KiB on AHCI), a block missed right after the last one read
   from the disk brings the next ones in with it (read ahead: blocks found
   in the cache meanwhile, a file's extent tree on every lookup, do not
   count), and a block about to be overwritten whole is not read at all.
   The cache is an eighth of the memory (at least 2048 blocks). */
#include <stdint.h>
#include "config.h"
#include "blk.h"
#include "../proc.h"
#include "../mm.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"

#define NBUF_MIN 2048
#define RUN    128                      /* blocks per request at most (and the disk's blk_max) */

#define BMAX   4096                     /* the largest block */

static struct buf *bufs;
static int nbuf;
static struct buf **hash;               /* nhash buckets, a power of two, one or two per buffer: with a
                                           fixed 4096 a 24 GiB machine's 786k buffers were 190 to a bucket,
                                           walked for every block with the big lock held */
static uint64_t nhash;
static struct buf lru;                  /* the list head: lru.next is the most recent */
static uint8_t *pool;
static uint8_t *staging;                /* one request's worth of several blocks (RUN * BMAX) */
static int staging_busy;                /* (a request using it sleeps: others go one block at a time) */
static struct buf *run[RUN];            /* that request's blocks: staging_busy's too */
static uint32_t run_seq[RUN];           /* and, of a write, their seq as they were copied */
static int ndirty;                      /* buffers dirty: a sync with none walks nothing (a raw device's
                                           read syncs first, every 64 KiB: the walk of a cache of 256k
                                           buffers cost 0.9 ms of each 1 ms; 0081) */

static void set_dirty(struct buf *b)
{
    if (!b->dirty) {
        ndirty++;
        b->dirtied = ticks;
    }
    b->dirty = 1;
    b->seq++;
}

static void clear_dirty(struct buf *b)
{
    if (b->dirty)
        ndirty--;
    b->dirty = 0;
}

/* until no one reads or writes b (the caller holds a ref) */
static void io_wait(struct buf *b)
{
    while (b->io) {
        b->iowait = 1;
        if (current)
            current->iostall++;         /* (psi.c) */
        sleep_nointr(b);
        if (current)
            current->iostall--;
    }
}

static void io_done(struct buf *b)
{
    b->io = 0;
    if (b->iowait) {
        b->iowait = 0;
        wakeup(b);
    }
}

static uint32_t spb(struct blkdev *d)   /* sectors per block */
{
    return d->bsize / 512;
}

static unsigned slot(struct blkdev *d, uint64_t blockno)
{
    return (unsigned)((blockno + d->rdev * 31u) & (nhash - 1));
}

static void forget(struct buf *b);

/* d's blocks are block_size bytes from now on (its cached ones, of another
   size, are written and forgotten) */
/* bdflush: what has been dirty 30 s written, looked at every 5 s (as
   Linux's dirty_expire_centisecs 3000 and dirty_writeback_centisecs 500);
   and every 30 s the filesystems' freed blocks committed (ext2.c's
   queue: written, then usable again, then told with -o discard). Before
   it nothing was written but at sync, fsync, umount or when the cache
   wanted the buffer: a day's work could go at a power cut. */
#define FLUSH_EVERY (5 * HZ)
#define FLUSH_AGE (30 * HZ)
void ext2_discard_commit_all(void);
void uvm_flush_mapped(void);
static int bwrite(struct buf *b);
static struct proc *flusher;
static int flush_chan;

static void flush_main(void *arg)
{
    (void)arg;
    uint64_t committed = ticks;
    for (;;) {
        sleep_nointr_until(&flush_chan, ticks + FLUSH_EVERY);
        uint64_t now = ticks;
        for (int i = 0; pool && ndirty && i < nbuf; i++) {
            struct buf *b = &bufs[i];
            if (b->valid && b->dirty && !b->io && now - b->dirtied >= FLUSH_AGE) {
                b->refs++;
                bwrite(b);              /* (an error: it stays dirty, tried again later; sync says it) */
                b->refs--;
            }
        }
        if (now - committed >= FLUSH_AGE) {
            committed = now;
            uvm_flush_mapped();         /* (shared mappings' pages: into these buffers, written next time round) */
            ext2_discard_commit_all();
        }
    }
}

int bcache_init(struct blkdev *d, uint32_t block_size)
{
    if (!flusher)
        flusher = kthread_create(flush_main, 0, "bdflush", 0);
    if (block_size < 512 || block_size > BMAX || (block_size & (block_size - 1)))
        return -EINVAL;
    if (!pool) {
        uint64_t want = frames_total() * PAGE_SIZE / 8 / BMAX;
        nbuf = want > NBUF_MIN ? (int)want : NBUF_MIN;
        bufs = kmalloc((uint64_t)nbuf * sizeof *bufs);
        pool = kpages_alloc((uint64_t)nbuf * BMAX / PAGE_SIZE);   /* (page-aligned: hibernation leaves empty ones out by page) */
        staging = kmalloc((uint64_t)RUN * BMAX);
        for (nhash = NBUF_MIN; nhash < (uint64_t)nbuf; nhash *= 2)
            ;
        uint64_t hpages = (nhash * sizeof *hash + PAGE_SIZE - 1) / PAGE_SIZE;
        hash = kpages_alloc(hpages);
        if (!bufs || !pool || !staging || !hash) {
            kfree(bufs);
            if (hash)
                kpages_free(hash, hpages);
            hash = 0;
            if (pool)
                kpages_free(pool, (uint64_t)nbuf * BMAX / PAGE_SIZE);
            kfree(staging);
            bufs = 0;
            pool = staging = 0;
            return -ENOMEM;
        }
        memset(hash, 0, nhash * sizeof *hash);
        lru.next = lru.prev = &lru;
        for (int i = 0; i < nbuf; i++) {
            struct buf *b = &bufs[i];
            memset(b, 0, sizeof *b);
            b->data = pool + (uint64_t)i * BMAX;
            b->next = lru.next;
            b->prev = &lru;
            lru.next->prev = b;
            lru.next = b;
        }
    }
    if (d->disk->ncached != d->nmine) {
        /* another device's blocks of this disk (a raw device's writes,
           blkdev.c): written and forgotten, so d never reads past them */
        bsync_dev(d);
        for (int i = 0; i < nbuf; i++)
            if (bufs[i].valid && bufs[i].dev != d && bufs[i].dev->disk == d->disk && !bufs[i].refs)
                forget(&bufs[i]);
    }
    if (block_size == d->bsize)
        return 0;
    if (d->bsize) {
        bsync_dev(d);
        for (int i = 0; i < nbuf; i++)
            if (bufs[i].dev == d && bufs[i].refs)
                return -EBUSY;
        for (int i = 0; i < nbuf; i++)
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

/* b valid (its block's contents) or not; its disk counts its valid
   buffers, so a raw write to a disk with none walks nothing */
static void set_valid(struct buf *b, int v)
{
    if (v && !b->valid)
        b->dev->disk->ncached++, b->dev->nmine++;
    else if (!v && b->valid)
        b->dev->disk->ncached--, b->dev->nmine--;
    b->valid = v;
}

/* an unpinned buffer: no longer d's block */
static void forget(struct buf *b)
{
    if (b->valid)
        unhash(b);
    clear_dirty(b);
    set_valid(b, 0);
    b->dev = 0;
}

static struct buf *lookup(struct blkdev *d, uint64_t blockno)
{
    for (struct buf *b = hash[slot(d, blockno)]; b; b = b->hnext)
        if (b->dev == d && b->blockno == blockno && b->valid)
            return b;
    return 0;
}

static int run_max(struct blkdev *d)
{
    if (!spb(d))
        return 1;                       /* (no block size: bwrite and bread refuse it) */
    int m = (int)(blk_max(d) / spb(d));
    return m < RUN ? m : RUN;
}

/* b alone */
static int write_one(struct buf *b)
{
    struct blkdev *d = b->dev;
    uint32_t n = spb(d), seq = b->seq;
    b->io = 1;
    int r = blk_io(d, b->blockno * n, b->data, n, 1);
    if (r == 0 && b->seq == seq)        /* (else changed meanwhile: to be written again) */
        clear_dirty(b);
    io_done(b);
    return r;
}

/* b (the caller holds a ref), and the dirty blocks around it, in one request */
static int bwrite(struct buf *b)
{
    io_wait(b);
    if (!b->dirty)
        return 0;                       /* (another wrote it) */
    struct blkdev *d = b->dev;
    uint32_t n = spb(d), bs = d->bsize;
    if (!n) {
        /* its device's block size was taken away under it (it should
           not be: bcache_drop_disk first): the data is gone, not written
           at a size it was not made for (ticket 0159) */
        clear_dirty(b);
        return -EIO;
    }
    int max = run_max(d);
    if (staging_busy)                   /* (another request has staging and run: this block alone) */
        return write_one(b);
    uint64_t first = b->blockno;
    while (first > 0 && (int)(b->blockno - first) < max - 1) {
        struct buf *p = lookup(d, first - 1);
        if (!p || !p->dirty || p->refs)
            break;
        first--;
    }
    int k = 0;
    for (uint64_t no = first; k < max; no++, k++) {
        struct buf *p = no == b->blockno ? b : lookup(d, no);
        if (!p || !p->dirty || (p != b && p->refs) || (no + 1) * n > d->sectors)
            break;
        run[k] = p;
    }
    if (k <= 1)
        return write_one(b);
    staging_busy = 1;
    for (int i = 0; i < k; i++) {
        memcpy(staging + (uint64_t)i * bs, run[i]->data, bs);
        run[i]->refs++;                 /* (none may go while the request sleeps) */
        run[i]->io = 1;
        run_seq[i] = run[i]->seq;
    }
    int r = blk_io(d, first * n, staging, n * (uint32_t)k, 1);
    staging_busy = 0;
    for (int i = 0; i < k; i++) {
        run[i]->refs--;
        if (r == 0 && run[i]->seq == run_seq[i])
            clear_dirty(run[i]);
        io_done(run[i]);
    }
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
        if (v->dev)
            set_valid(v, 0);
        v->dev = d;
        v->blockno = blockno;
        v->refs = 1;
        v->hnext = hash[slot(d, blockno)];
        hash[slot(d, blockno)] = v;
        lru_front(v);
        return v;
    }
}

/* bring the blocks after blockno in with it, up to a run, if they are not
   cached: one request. b is blockno's buffer, pinned and not valid. The
   number read (1..), or what failed. */
static int read_run(struct blkdev *d, struct buf *b)
{
    uint32_t n = spb(d), bs = d->bsize;
    int max = run_max(d);
    if (staging_busy) {
        int r = blk_io(d, b->blockno * n, b->data, n, 0);
        return r < 0 ? r : 1;
    }
    staging_busy = 1;                   /* (bget below may sleep writing a block out) */
    run[0] = b;
    int k = 1;
    while (k < max && (b->blockno + k + 1) * n <= d->sectors && !lookup(d, b->blockno + k)) {
        struct buf *p = bget(d, b->blockno + k);
        if (!p)
            break;
        if (p->valid || p->io) {        /* (it came in while bget slept, or comes) */
            p->refs--;
            break;
        }
        p->io = 1;
        run[k++] = p;
    }
    int r = blk_io(d, b->blockno * n, staging, n * (uint32_t)k, 0);
    staging_busy = 0;
    for (int i = 0; i < k; i++) {
        if (r == 0) {
            memcpy(run[i]->data, staging + (uint64_t)i * bs, bs);
            set_valid(run[i], 1);
        } else if (i) {
            unhash(run[i]);
        }
        if (i) {
            io_done(run[i]);
            run[i]->refs--;
        }
    }
    return r < 0 ? r : k;
}

/* bget, and whoever reads the block waited for: valid, or its io is the caller's to do */
static struct buf *bget_settled(struct blkdev *d, uint64_t blockno)
{
    for (;;) {
        struct buf *b = bget(d, blockno);
        if (!b || b->valid || !b->io)
            return b;
        io_wait(b);
        if (b->valid)
            return b;
        b->refs--;                      /* (that read failed, and its buffer is no longer the block's: again) */
    }
}

struct buf *bread(struct blkdev *d, uint64_t blockno)
{
    if (!pool || !d->bsize)
        return 0;
    struct buf *b = bget_settled(d, blockno);
    if (!b)
        return 0;
    if (!b->valid) {
        /* read ahead when the disk's last read ended right before it (a
           file read in order; or a table) */
        b->io = 1;
        int r = d->last_read == blockno && blockno ? read_run(d, b)
              : blk_io(d, blockno * spb(d), b->data, spb(d), 0);
        if (r < 0) {
            unhash(b);
            io_done(b);
            b->refs--;
            return 0;
        }
        set_valid(b, 1);
        io_done(b);
        d->last_read = blockno + (r > 0 ? (uint64_t)r : 1);
    }
    return b;
}

/* pinned, its contents whatever is cached (else undefined): for a caller
   about to overwrite all of it */
struct buf *bget_whole(struct blkdev *d, uint64_t blockno)
{
    if (!pool || !d->bsize)
        return 0;
    struct buf *b = bget_settled(d, blockno);
    if (b)
        set_valid(b, 1);
    return b;
}

struct buf *bget_zero(struct blkdev *d, uint64_t blockno)
{
    if (!pool || !d->bsize)
        return 0;
    struct buf *b = bget_settled(d, blockno);
    if (!b)
        return 0;
    memset(b->data, 0, d->bsize);
    set_valid(b, 1);
    set_dirty(b);
    return b;
}

/* b (held, dirty) on the disk now: what points to it may be written after */
int bwrite_held(struct buf *b)
{
    return bwrite(b);
}

void bdirty(struct buf *b)
{
    set_dirty(b);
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
    if (!pool || !d->disk->ncached)     /* (a raw disk's writes: nothing of it cached) */
        return;
    uint64_t lo = d->start + sector, hi = lo + n;       /* on the disk */
    for (int i = 0; i < nbuf; i++) {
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
    if (!pool || !ndirty)
        return 0;
    for (int i = 0; i < nbuf && ndirty; i++) {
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

/* every block of d's disk written and forgotten, held ones waited for:
   until the caller sleeps again none comes back, so it may change the
   disk's block size, binding or size (a loop's: ticket 0159) */
void bcache_drop_disk(struct blkdev *d)
{
    if (!pool)
        return;
    for (int tries = 0;; tries++) {
        sync_some(d->disk);
        int busy = 0;
        for (int i = 0; i < nbuf; i++) {
            struct buf *b = &bufs[i];
            if (b->valid && b->dev->disk == d->disk && (b->refs || (b->dirty && tries < 8)))
                busy = 1;
        }
        if (!busy)
            break;
        sleep_nointr_until(&tries, ticks + 1);   /* (a reader or writer in its I/O: let it finish; a tick, so interrupts come) */
    }
    for (int i = 0; i < nbuf; i++)
        if (bufs[i].valid && bufs[i].dev->disk == d->disk)
            forget(&bufs[i]);           /* (a block that would not write after 8 tries: lost, as an I/O error) */
}

int bsync(void)
{
    return sync_some(0);
}

/* Hibernation leaves a clean cache out of its image (an eighth of RAM:
   768 MiB of 6 GiB): what no one holds and is written is forgotten
   before, so the image's records say empty, and the pages behind them
   need not be kept (power.c, arch_hibernate) */
void bcache_drop_idle(void)
{
    for (int i = 0; i < nbuf; i++)
        if (bufs[i].dev && !bufs[i].refs && !bufs[i].dirty)
            forget(&bufs[i]);
}

int bcache_nbuf(void)
{
    return pool ? nbuf : 0;
}

void *bcache_empty_data(int i)
{
    struct buf *b = &bufs[i];
    return !b->valid && !b->refs && !b->dirty && !b->dev ? b->data : 0;
}

int bsync_dev(struct blkdev *d)
{
    return sync_some(d->disk);
}

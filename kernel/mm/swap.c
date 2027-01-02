/* Rainyday: swap (ticket 0216).

   zram: /dev/zramN, block devices whose pages are kept compressed in RAM
   (LZ4's block format, lib/lz.c; a page of zeros or of one repeated word
   takes no room at all). Usable as any disk (mkswap, a filesystem); sized
   by /sys/block/zramN/disksize, as Linux's, and capped by mem_limit.

   Swap: swapon(2) on a device mkswap prepared (Linux's header, version 1).
   When memory runs short (mm/oom.c, a cgroup's memory.max or memory.high:
   after the page cache's clean pages) private pages that one mapping alone
   uses go out: unmapped and shot down first (no thread writes them after),
   stored, and the page table entry left holding the swap entry
   (vm_set_soft). The next touch faults them back in (uvm.c's fault). A
   fork's child names the same entries (counted); munmap, exit, mremap and
   the rest let go of or move them.

   Not taken: shared mappings (their file keeps them), device memory, pages
   a device pinned (DMA, KVM's guests), copy-on-write pages still shared
   after a fork, and mlock's (VMA_LOCKED). A huge page is split and goes page
   by page, once the small ones are not enough.

   Which pages: a clock over each address space, the accessed bit asked
   and cleared (vm_young): a page used since the last look is passed over
   once. Everything under the big lock; putting out never sleeps (RAM
   only), so a fault meanwhile cannot find a page half gone.

   A disk or a file (step 2): the same pool in front of it, as Linux's
   zswap. A page put out is kept compressed in RAM first (never a sleep);
   kswapd0 writes the oldest ones to their slots on the disk, as they are
   (a page a slot), once the pool passes its share of RAM
   (/sys/module/zswap/parameters: max_pool_percent, accept_threshold_percent;
   enabled N: written out at once), and before anyone is killed for want of
   memory (swap_wait). A page on the disk is read back by its fault, which
   sleeps meanwhile: after it, the entry is looked at again (another thread
   may have brought it in, or let it go). A file must have no holes (as
   Linux): its pages' places come from fiemap, once; a page not in one piece
   on the disk is not used. Nobody writes the file while it is swap (ETXTBSY).

   The arch must keep such entries (vm_set_soft): x86-64 does; elsewhere
   uvm.c's defaults refuse them, and swapon says EINVAL. */
#include "swap.h"
#include "../proc.h"
#include "../mm.h"
#include "vm.h"
#include "../kprintf.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#include "../lib/lz.h"
#include "../fs.h"
#include "../memcg.h"
#include "../cred.h"
#include "../dev/blk.h"
#include "../uaccess.h"

#define ZRAM_DEVS   1
#define SWAP_AREAS  8
#define RAW_OVER    3072                /* compressed past this: kept as it is (a frame of its own) */

/* ---- the compressed pages' pool: frames of blobs, each blob a 16-bit
   length then its bytes; a frame's first 4 bytes its bump offset and the
   live bytes in it. A frame whose blobs are all gone goes back. ---- */
struct ph { uint16_t used, live; };
#define PH ((uint16_t)sizeof(struct ph))

static uint64_t pool_cur;               /* the frame blobs go into now (0: none) */
static uint64_t pool_frames;            /* frames held by the pool (blob frames and kept pages) */
static uint64_t pool_bytes;             /* compressed bytes stored */

/* a frame for the pool: spare (a page just put out, its contents read
   already) if given, else a new one; 0: none */
static uint64_t pool_frame(uint64_t *spare)
{
    uint64_t pa = 0;
    if (spare && *spare) {
        pa = *spare;
        *spare = 0;
        uint16_t o = frame_owner(pa);   /* (the kernel's from now: no cgroup's) */
        if (o) {
            memcg_uncharge(o, 1);
            frame_own(pa, 0);
        }
    } else if (!(pa = frame_alloc()))
        return 0;
    pool_frames++;
    return pa;
}

static void pool_frame_free(uint64_t pa)
{
    pool_frames--;
    frame_free(pa);
}

/* n bytes into the pool: their place (the length's), or 0 */
static uint64_t blob_put(const uint8_t *src, uint16_t n, uint64_t *spare)
{
    struct ph *h = pool_cur ? (struct ph *)P2V(pool_cur) : 0;
    if (!h || h->used + 2u + n > PAGE_SIZE) {
        uint64_t pa = pool_frame(spare);
        if (!pa)
            return 0;
        if (h && h->live == 0)
            pool_frame_free(pool_cur);  /* (the old one held nothing any more) */
        pool_cur = pa;
        h = (struct ph *)P2V(pa);
        h->used = PH;
        h->live = 0;
    }
    uint64_t at = pool_cur + h->used;
    uint8_t *d = (uint8_t *)P2V(at);
    d[0] = (uint8_t)n;
    d[1] = (uint8_t)(n >> 8);
    memcpy(d + 2, src, n);
    h->used = (uint16_t)(h->used + 2 + n + (n & 1));    /* (lengths stay 2-aligned) */
    h->live = (uint16_t)(h->live + 2 + n);
    pool_bytes += n;
    return at;
}

static void blob_free(uint64_t at)
{
    uint64_t pa = at & ~(uint64_t)(PAGE_SIZE - 1);
    struct ph *h = (struct ph *)P2V(pa);
    const uint8_t *d = (const uint8_t *)P2V(at);
    uint16_t n = (uint16_t)(d[0] | d[1] << 8);
    h->live = (uint16_t)(h->live - 2 - n);
    pool_bytes -= n;
    if (h->live == 0) {
        if (pa == pool_cur)
            h->used = PH;               /* (the one being filled: from its start again) */
        else
            pool_frame_free(pa);
    }
}

/* ---- a page's contents, kept: what a zram page or a swap slot holds ---- */
enum { Z_EMPTY, Z_ZERO, Z_FILL, Z_BLOB, Z_RAW, Z_DISK };
struct zent {
    uint64_t loc;                       /* Z_FILL: the word; Z_BLOB: the blob; Z_RAW: the frame */
    uint32_t refs;                      /* a swap slot's: page table entries naming it (0: free) */
    uint8_t state;                      /* (Z_DISK: on a disk area's disk, in the slot's own place) */
    uint8_t pend;                       /* a disk area's free slot whose old page is still on the disk: to be discarded */
    uint16_t owner;                     /* a swap slot's: the cgroup counted for it (memcg's owner number; 0: none) */
};
#define SLOT_BAD 0xFFFFFFFFu            /* refs: a slot never used (a file's page not in one piece) */
#define SLOT_HIB 0xFFFFFFFEu            /* refs: a slot hibernation's image is written to (swap_hib_begin) */

static struct lz_state lzs;
static uint8_t ztmp[PAGE_SIZE];         /* (under the big lock: one at a time) */

static void zent_clear(struct zent *z)
{
    if (z->state == Z_BLOB)
        blob_free(z->loc);
    else if (z->state == Z_RAW)
        pool_frame_free(z->loc);
    z->state = Z_EMPTY;
    z->loc = 0;
}

/* the RAM z takes (its blob, or its frame) */
static uint64_t zent_bytes(const struct zent *z)
{
    if (z->state == Z_RAW)
        return PAGE_SIZE;
    if (z->state != Z_BLOB)
        return 0;
    const uint8_t *d = (const uint8_t *)P2V(z->loc);
    return 2u + (uint64_t)(d[0] | d[1] << 8);
}

/* a page's 4096 bytes into z (whatever it held let go). spare: a frame the
   caller gives up (src may be in it), used if a frame is needed, else left
   as it was. 0, or -ENOMEM */
static int zent_store(struct zent *z, const uint8_t *src, uint64_t *spare, uint64_t limit)
{
    const uint64_t *w = (const uint64_t *)src;
    uint64_t first = w[0];
    int same = 1;
    for (unsigned i = 1; i < PAGE_SIZE / 8; i++)
        if (w[i] != first) {
            same = 0;
            break;
        }
    zent_clear(z);
    if (same) {
        z->state = first ? Z_FILL : Z_ZERO;
        z->loc = first;
        return 0;
    }
    if (limit && pool_frames >= limit)
        return -ENOMEM;
    uint32_t n = lz_compress(&lzs, src, PAGE_SIZE, ztmp, RAW_OVER);
    if (n) {
        uint64_t at = blob_put(ztmp, (uint16_t)n, spare);
        if (!at)
            return -ENOMEM;
        z->state = Z_BLOB;
        z->loc = at;
        return 0;
    }
    /* incompressible: the page as it is, in a frame of its own (the spare
       itself when src is in it: no copy) */
    uint64_t pa = pool_frame(spare);
    if (!pa)
        return -ENOMEM;
    if ((const void *)src != P2V(pa))
        memcpy(P2V(pa), src, PAGE_SIZE);
    z->state = Z_RAW;
    z->loc = pa;
    return 0;
}

static int zent_load(const struct zent *z, uint8_t *dst)
{
    switch (z->state) {
    case Z_EMPTY:
    case Z_ZERO:
        memset(dst, 0, PAGE_SIZE);
        return 0;
    case Z_FILL:
        for (unsigned i = 0; i < PAGE_SIZE / 8; i++)
            ((uint64_t *)dst)[i] = z->loc;
        return 0;
    case Z_RAW:
        memcpy(dst, P2V(z->loc), PAGE_SIZE);
        return 0;
    case Z_DISK:
        return -EIO;                    /* (read from the disk: swap_in's) */
    }
    const uint8_t *d = (const uint8_t *)P2V(z->loc);
    uint16_t n = (uint16_t)(d[0] | d[1] << 8);
    if (lz_decompress(d + 2, n, dst, PAGE_SIZE) < 0) {
        kprintf("swap: a compressed page does not decompress (%#llx)\n", (unsigned long long)z->loc);
        return -EIO;
    }
    return 0;
}

/* ---- zram devices ---- */
struct zram {
    struct blkdev *d;
    struct zent *ents;                  /* a page each (0: no disksize yet) */
    uint64_t pages;
    uint64_t limit;                     /* mem_limit, in frames (0: none) */
    int swap;                           /* the area using it (+1), 0: none */
    uint64_t stored;                    /* pages not empty (mm_stat's orig_data_size) */
};
static struct zram zrams[ZRAM_DEVS];

static int zram_rw(struct blkdev *d, uint64_t sector, void *buf, uint32_t nsect, int write)
{
    struct zram *z = d->priv;
    if (!z->ents)
        return -EIO;
    if (write && z->swap)
        return -EIO;                    /* (swap's own: written through the swap code alone) */
    uint8_t *b = buf;
    uint64_t at = sector * 512, end = at + (uint64_t)nsect * 512;
    static uint8_t page[PAGE_SIZE];
    while (at < end) {
        uint64_t pg = at / PAGE_SIZE, in = at % PAGE_SIZE;
        uint64_t m = PAGE_SIZE - in < end - at ? PAGE_SIZE - in : end - at;
        if (pg >= z->pages)
            return -EIO;
        struct zent *e = &z->ents[pg];
        if (!write) {
            if (zent_load(e, page) < 0)
                return -EIO;
            memcpy(b, page + in, m);
        } else {
            int was = e->state != Z_EMPTY;
            const uint8_t *src = b;
            if (m < PAGE_SIZE) {
                if (zent_load(e, page) < 0)
                    return -EIO;
                memcpy(page + in, b, m);
                src = page;
            }
            if (zent_store(e, src, 0, z->limit) < 0)
                return -EIO;
            z->stored += !was;
        }
        b += m;
        at += m;
    }
    return 0;
}

static void zram_reset(struct zram *z)
{
    for (uint64_t i = 0; z->ents && i < z->pages; i++)
        zent_clear(&z->ents[i]);
    if (z->ents)
        kpages_free(z->ents, (z->pages * sizeof *z->ents + PAGE_SIZE - 1) / PAGE_SIZE);
    z->ents = 0;
    z->pages = 0;
    z->stored = 0;
    z->d->sectors = 0;
}

void zram_init(void)
{
    for (int i = 0; i < ZRAM_DEVS; i++) {
        char name[16] = "zram0";
        name[4] = (char)('0' + i);
        zrams[i].d = blk_add(name, DEV(ZRAM_MAJOR, i), 0, 0, zram_rw, &zrams[i]);
        if (zrams[i].d)
            zrams[i].d->noparts = 1;
    }
}

static long text_out(const char *s, uint64_t off, void *buf, uint64_t n)
{
    uint64_t len = strlen(s);
    if (off >= len)
        return 0;
    if (n > len - off)
        n = len - off;
    memcpy(buf, s + off, n);
    return (long)n;
}

/* a size as Linux's memparse: digits, then K, M, G or T */
static int size_in(const char *s, uint64_t *out)
{
    uint64_t v = 0;
    int any = 0;
    while (*s >= '0' && *s <= '9') {
        if (v > (UINT64_MAX - 9) / 10)
            return -1;                  /* (more digits than 64 bits hold: not wrapped round to a small size) */
        v = v * 10 + (uint64_t)(*s++ - '0');
        any = 1;
    }
    if (!any)
        return -1;
    int sh = 0;
    switch (*s) {
    case 'k': case 'K': sh = 10; s++; break;
    case 'm': case 'M': sh = 20; s++; break;
    case 'g': case 'G': sh = 30; s++; break;
    case 't': case 'T': sh = 40; s++; break;
    }
    if (*s == '\n')
        s++;
    if (*s)
        return -1;
    if (v > (UINT64_MAX >> sh))
        return -1;
    *out = v << sh;
    return 0;
}

long zram_attr(struct blkdev *d, int which, uint64_t off, void *buf, uint64_t n, int write)
{
    struct zram *z = 0;
    for (int i = 0; i < ZRAM_DEVS; i++)
        if (zrams[i].d == d)
            z = &zrams[i];
    if (!z)
        return -ENODEV;
    char t[128];
    if (!write) {
        switch (which) {
        case ZA_DISKSIZE: ksnprintf(t, sizeof t, "%llu\n", (unsigned long long)(z->pages * PAGE_SIZE)); break;
        case ZA_ALGO: ksnprintf(t, sizeof t, "[lz4]\n"); break;
        case ZA_INITSTATE: ksnprintf(t, sizeof t, "%d\n", z->ents != 0); break;
        case ZA_MEM_LIMIT: ksnprintf(t, sizeof t, "%llu\n", (unsigned long long)(z->limit * PAGE_SIZE)); break;
        case ZA_MAX_STREAMS: ksnprintf(t, sizeof t, "1\n"); break;
        case ZA_MM_STAT:
            /* orig_data_size compr_data_size mem_used_total mem_limit
               mem_used_max same_pages pages_compacted huge_pages huge_pages_since */
            ksnprintf(t, sizeof t, "%8llu %8llu %8llu %8llu %8llu %8d %8d %8d %8d\n",
                      (unsigned long long)(z->stored * PAGE_SIZE), (unsigned long long)pool_bytes,
                      (unsigned long long)(pool_frames * PAGE_SIZE), (unsigned long long)(z->limit * PAGE_SIZE),
                      (unsigned long long)(pool_frames * PAGE_SIZE), 0, 0, 0, 0);
            break;
        default: return -EINVAL;
        }
        return text_out(t, off, buf, n);
    }
    if (!capable(CAP_SYS_ADMIN))
        return -EACCES;
    if (off || n >= sizeof t)
        return -EINVAL;
    memcpy(t, buf, n);
    t[n] = 0;
    uint64_t v;
    switch (which) {
    case ZA_DISKSIZE: {
        if (z->ents)
            return -EBUSY;              /* (reset first, as Linux) */
        if (size_in(t, &v) < 0 || v < PAGE_SIZE)
            return -EINVAL;
        uint64_t pages = v / PAGE_SIZE;
        if (pages > (frames_total() * 4))      /* (a quarter of the entries' room past RAM: refused) */
            return -EINVAL;
        uint64_t fr = (pages * sizeof(struct zent) + PAGE_SIZE - 1) / PAGE_SIZE;
        struct zent *e = kpages_alloc(fr);
        if (!e)
            return -ENOMEM;
        memset(e, 0, fr * PAGE_SIZE);
        z->ents = e;
        z->pages = pages;
        z->d->sectors = pages * (PAGE_SIZE / 512);
        return (long)n;
    }
    case ZA_ALGO:
        if (z->ents)
            return -EBUSY;
        if (strcmp(t, "lz4") && strcmp(t, "lz4\n"))
            return -EINVAL;             /* (one compressor here) */
        return (long)n;
    case ZA_RESET:
        if (size_in(t, &v) < 0)
            return -EINVAL;
        if (!v)
            return (long)n;
        if (z->swap || z->d->opens || mount_uses(z->d))
            return -EBUSY;
        bcache_drop_disk(z->d);         /* (its cached blocks: of what goes now) */
        zram_reset(z);
        return (long)n;
    case ZA_MEM_LIMIT:
        if (size_in(t, &v) < 0)
            return -EINVAL;
        z->limit = v / PAGE_SIZE + (v % PAGE_SIZE != 0);     /* (rounded up, never wrapped round to small) */
        return (long)n;
    case ZA_MAX_STREAMS:
        return (long)n;                 /* (a hint: one here) */
    }
    return -EACCES;
}

/* ---- swap areas ---- */
struct area {
    int on;
    int closing;                        /* swapoff under way: nothing new goes there */
    int prio;
    struct zram *z;                     /* zram's: its device's pages are its slots (0: a disk's, a file's) */
    struct zent *ents;                  /* the slots */
    uint64_t slots;                     /* 1 .. slots-1 usable (0 is the header) */
    uint64_t used;
    uint64_t bad;                       /* slots never used (SLOT_BAD) */
    uint64_t next;                      /* where the search for a free slot starts */
    struct blkdev *bd;                  /* a disk's or a file's: where the slots are */
    struct inode *ip;                   /* the device node or the file (held) */
    uint64_t *sect;                     /* a file's: each slot's first sector (NO_SECT: none) */
    uint64_t sect_pages;                /* (sect's size, in frames) */
    uint64_t hand;                      /* kswapd0's clock */
    uint64_t staged;                    /* slots whose page is still in RAM only */
    int io;                             /* reads and writes under way (swapoff waits for them) */
    int full;                           /* zram's pool at its mem_limit: the next area takes them (till one goes) */
    int file;
    int dpages;                         /* swapon's discard (0222): freed slots told to the disk, in runs */
    uint64_t pend;                      /* slots marked so (zent.pend) */
    char name[64];
};
#define NO_SECT (~0ull)
/* an area's slots at most: what a swap entry holds (sv: area << 32 | slot,
   plus one). 32-bit ports keep less in a page table entry: ARMv6 2^25
   slots, riscv32 and MIPS 2^26 (their vm_set_soft refuses more) */
#define SLOTS_MAX (sizeof(void *) == 4 ? (1ULL << 25) : (1ULL << 32) - 1)
static struct area areas[SWAP_AREAS];
int swap_used;
static uint64_t pswpin, pswpout, zswpin, zswpout, zswpwb;

/* zswap's parameters: the share of RAM a disk area's pool may take, the
   share past which kswapd0 writes it out (and down to 10 points below) */
static int zswap_on = 1, zswap_pct = 20, zswap_accept = 90;
static uint64_t stage_bytes, stage_ents;        /* disk areas' pages still in RAM */
static struct proc *wb_thread;
static uint8_t *wb_buf;
#define WB_BATCH 16
static int wb_chan, wb_done, wb_running, wb_force, wb_pause;
#define DISC_BATCH 256                  /* (slots pending before kswapd0 discards: 1 MiB, Linux's cluster) */
static uint64_t wb_progress;

static uint64_t stage_max(void)
{
    uint64_t m = frames_total() * (uint64_t)zswap_pct / 100 * PAGE_SIZE;
    return zswap_on ? m : 256 * PAGE_SIZE;      /* (off: a little, written out at once) */
}

static int staged(const struct area *a, const struct zent *z)
{
    return !a->z && (z->state == Z_BLOB || z->state == Z_RAW);
}

/* z (of a) let go of; a staged page's RAM no longer counted */
static void ent_clear(struct area *a, struct zent *z)
{
    if (staged(a, z)) {
        stage_bytes -= zent_bytes(z);
        stage_ents--;
        a->staged--;
    }
    zent_clear(z);
}

static uint64_t slot_sector(const struct area *a, uint64_t s)
{
    return a->sect ? a->sect[s] : s * (PAGE_SIZE / 512);
}

static uint64_t area_free(const struct area *a)
{
    return a->slots - 1 - a->bad - a->used;
}

/* sv: (area << 32 | slot) + 1 */
static struct zent *ent_of(uint64_t sv, struct area **ap)
{
    uint64_t v = sv - 1;
    uint64_t a = v >> 32, s = v & 0xFFFFFFFFu;
    if (a >= SWAP_AREAS || !areas[a].on || s == 0 || s >= areas[a].slots) {
        kprintf("swap: a bad entry %#llx\n", (unsigned long long)sv);
        return 0;
    }
    if (ap)
        *ap = &areas[a];
    return &areas[a].ents[s];
}

/* a free slot in the best area with one: its sv, or 0 */
static uint64_t slot_alloc(struct area **ap)
{
    struct area *best = 0;
    for (int i = 0; i < SWAP_AREAS; i++)
        if (areas[i].on && !areas[i].closing && !areas[i].full && area_free(&areas[i]) &&
            (!best || areas[i].prio > best->prio))
            best = &areas[i];
    if (!best)
        return 0;
    for (uint64_t k = 0; k < best->slots; k++) {
        uint64_t s = best->next + k;
        if (s >= best->slots)
            s -= best->slots - 1;       /* (wraps to 1) */
        if (s == 0)
            continue;
        if (best->ents[s].refs == 0) {
            best->next = s + 1 < best->slots ? s + 1 : 1;
            *ap = best;
            return ((uint64_t)(best - areas) << 32 | s) + 1;
        }
    }
    return 0;
}

void swap_ref(uint64_t sv)
{
    struct zent *e = ent_of(sv, 0);
    if (e)
        e->refs++;
}

/* one reference to a's slot e let go of; the last: the slot free */
static void slot_put(struct area *a, struct zent *e)
{
    if (!e->refs || e->refs >= SLOT_HIB)
        return;
    if (--e->refs == 0) {
        memcg_swap_uncharge(e->owner);
        e->owner = 0;
        if (a->dpages && e->state == Z_DISK && !e->pend) {
            e->pend = 1;                /* (its page on the disk: discarded later, with others) */
            if (++a->pend >= DISC_BATCH && !wb_running)
                wakeup(&wb_chan);
        }
        ent_clear(a, e);
        a->full = 0;
        a->used--;
        if (a->z)
            a->z->stored--;
    }
}

void swap_put(uint64_t sv)
{
    struct area *a;
    struct zent *e = ent_of(sv, &a);
    if (e)
        slot_put(a, e);
}

void swap_drop_range(uint64_t pml4, uint64_t lo, uint64_t hi)
{
    if (!swap_used)
        return;
    for (uint64_t va = vm_next_soft(pml4, lo, hi); va < hi; va = vm_next_soft(pml4, va + PAGE_SIZE, hi)) {
        uint64_t sv = vm_get_soft(pml4, va);
        vm_set_soft(pml4, va, 0);
        if (sv)
            swap_put(sv);
    }
}

/* the page named by sv back at p's va, with the rights its
   region has: 0, -ENOMEM (no frame: the caller makes room and tries again),
   -EIO */
int swap_in(struct proc *p, uint64_t va, uint64_t sv)
{
    struct area *a;
    struct zent *e = ent_of(sv, &a);
    if (!e)
        return -EIO;
    uint64_t pa = frame_alloc_user(va);
    if (!pa)
        return -ENOMEM;
    if (memcg_charge(p, pa, 1, MEMCG_ANON, MEMCG_WAIT) < 0) {
        frame_free(pa);
        return -ENOMEM;
    }
    if (e->state == Z_DISK) {
        /* read from the disk, asleep: the slot held meanwhile; then the
           entry looked at again (another thread may have brought the page
           in, or let it go: the fault is just tried again) */
        struct mm *mm = p->mm;
        e->refs++;
        a->io++;
        int r = blk_io(a->bd, slot_sector(a, (sv - 1) & 0xFFFFFFFFu), P2V(pa), PAGE_SIZE / 512, 0);
        if (--a->io == 0)
            wakeup(&a->io);
        if (r < 0 || p->mm != mm || vm_get_soft(mm->pml4, va) != sv) {
            if (r < 0)
                kprintf("swap: a page did not read from %s (%d)\n", a->name, r);
            frame_free(pa);
            swap_put(sv);
            return r < 0 ? -EIO : 0;
        }
        e->refs--;                      /* (ours: the entry's own still held) */
    } else {
        if (zent_load(e, P2V(pa)) < 0) {
            frame_free(pa);
            return -EIO;
        }
        zswpin += staged(a, e);         /* (from the pool before a disk) */
    }
    /* the region's rights as they are now: an mprotect while the disk was
       read found no page to change */
    struct vma *v = uvm_find(p, va);
    if (!v) {                           /* (cannot be: munmap lets go of its entries) */
        frame_free(pa);
        return -EIO;
    }
    vm_set_soft(p->mm->pml4, va, 0);
    if (vm_map(p->mm->pml4, va, pa, uvm_page_flags(v)) < 0) {
        vm_set_soft(p->mm->pml4, va, sv);
        frame_free(pa);
        return -ENOMEM;
    }
    swap_put(sv);
    pswpin++;
    return 0;
}

/* ---- putting pages out ---- */
static uint64_t scan_gen;
static int scan_from;                   /* the process the last pass stopped at */

/* p's page at va out, if it may go: 1 out, 0 not, -1 no room left */
static int page_out(struct proc *p, struct vma *v, uint64_t va, struct memcg *of, int pass)
{
    uint64_t pml4 = p->mm->pml4;
    uint64_t e = vm_entry(pml4, va);
    int huge = vm_is_huge(pml4, va);
    if (!(e & PTE_P) || (huge && pass == 0))
        return 0;                       /* (a huge page only if the small ones were not enough) */
    uint64_t pa = PTE_ADDR(e);
    if (pa == frame_kept || !frame_is_ram(pa) || frame_refs(pa) != 1 || frame_pins(pa))
        return 0;
    /* pass 0: pages not used since the last look; 1: any (pass 0 cleared
       the bits); 2: below a cgroup's memory.low too */
    if (!memcg_reclaimable(of, pa, pass == 2))
        return 0;
    if (vm_young(pml4, va) && pass == 0)
        return 0;                       /* (used lately: another chance) */
    if (huge) {                         /* split (its rights as they are), then page by page as any */
        vm_protect(pml4, va, e & (PTE_U | PTE_W | PTE_NX));
        if (vm_is_huge(pml4, va))
            return 0;                   /* (no frame for the table) */
        e = vm_entry(pml4, va);
    }
    (void)v;
    struct area *a;
    uint64_t sv = slot_alloc(&a);
    if (!sv) {
        memcg_swap_fail(pa);
        return -1;
    }
    int own = memcg_swap_charge(pa);    /* (before zent_store: the frame may become the pool's) */
    if (own < 0)
        return 0;                       /* (its cgroup's memory.swap.max: not this one) */
    struct zent *z = &a->ents[(sv - 1) & 0xFFFFFFFFu];
    if (!a->z && stage_bytes + PAGE_SIZE > stage_max()) {
        wb_force = 1;                   /* (the pool before the disk is full: kswapd0 writes) */
        wakeup(&wb_chan);
        memcg_swap_uncharge(own);
        return -1;
    }
    vm_unmap(pml4, va);
    tlb_defer_now();                    /* (no thread writes it through an old translation now) */
    uint64_t spare = pa;
    if (zent_store(z, P2V(pa), &spare, a->z ? a->z->limit : 0) < 0) {
        vm_map(pml4, va, pa, e & (PTE_U | PTE_W | PTE_NX));   /* (put back as it was) */
        memcg_swap_uncharge(own);
        if (a->z && a->z->limit) {
            a->full = 1;                /* (its pool at mem_limit: the next area, if any) */
            return 0;
        }
        return -1;
    }
    if (vm_set_soft(pml4, va, sv) < 0) {
        /* (cannot be: the table held the page a moment ago) */
        kprintf("swap: no entry for %#llx\n", (unsigned long long)va);
        uint64_t back = frame_alloc();
        if (back && zent_load(z, P2V(back)) == 0)
            vm_map(pml4, va, back, e & (PTE_U | PTE_W | PTE_NX));
        zent_clear(z);
        if (spare)
            frame_free(spare);
        memcg_swap_uncharge(own);
        return -1;
    }
    z->refs = 1;
    z->owner = (uint16_t)own;
    a->used++;
    if (z->pend) {                      /* (taken again: its place will be written, never discarded) */
        z->pend = 0;
        a->pend--;
    }
    if (a->z)
        a->z->stored++;
    else if (staged(a, z)) {
        stage_bytes += zent_bytes(z);
        stage_ents++;
        a->staged++;
        zswpout++;
        if (!wb_running && stage_bytes > stage_max() / 100 * (uint64_t)(zswap_on ? zswap_accept : 0))
            wakeup(&wb_chan);
    }
    if (spare)
        frame_free(spare);              /* (its contents kept elsewhere) */
    swap_used = 1;
    pswpout++;
    return 1;
}

static int may_scan(struct vma *v)
{
    return !v->shared && !(v->flags & (VMA_IO | VMA_LOCKED));
}

/* up to want pages out, for the cgroup of (0: the machine): the count */
uint64_t swap_reclaim(uint64_t want, struct memcg *of)
{
    int any = 0;
    for (int i = 0; i < SWAP_AREAS; i++)
        any |= areas[i].on && !areas[i].closing && !areas[i].full && area_free(&areas[i]) != 0;
    if (!any || !want)
        return 0;
    uint64_t got = 0;
    for (int pass = 0; pass < 3 && got < want; pass++) {
        scan_gen++;
        for (int k = 0; k < proc_hi && got < want; k++) {
            int i = (scan_from + k) % proc_hi;
            struct proc *p = &procs[i];
            if (p->state == P_UNUSED || p->state == P_ZOMBIE || p->state == P_EMBRYO || !p->mm ||
                p->mm->swap_gen == scan_gen)
                continue;
            p->mm->swap_gen = scan_gen;
            /* from its clock hand (low addresses not asked first each time)
               to its end, then from its start up to the hand */
            struct mm *mm = p->mm;
            uint64_t hand = mm->swap_hand, last = hand;
            int stop = 0;
            for (int round = 0; round < 2 && !stop && got < want; round++) {
                uint64_t lo = round ? 0 : hand, hi = round ? hand : USER_TOP;
                for (struct vma *v = mm->vmas; v && got < want && !stop; v = v->next) {
                    if (!may_scan(v) || v->end <= lo || v->start >= hi)
                        continue;
                    uint64_t a = v->start > lo ? v->start : lo, b = v->end < hi ? v->end : hi;
                    for (uint64_t va = vm_next(mm->pml4, a, b); va < b && got < want;
                         va = vm_next(mm->pml4, va + PAGE_SIZE, b)) {
                        int r = page_out(p, v, va, of, pass);
                        if (r < 0) {
                            stop = 1;
                            break;
                        }
                        got += (uint64_t)r;
                        last = va + PAGE_SIZE;
                    }
                }
                if (!round && got < want && !stop)
                    last = 0;           /* (its end reached: from its start next time) */
            }
            mm->swap_hand = last;
            if (stop)
                return got;
            if (got >= want)
                scan_from = (i + 1) % proc_hi;
        }
    }
    return got;
}

/* ---- kswapd0: disk areas' pages out of RAM, onto their disks ---- */
/* the free slots in [s0, s1) (all, or only those marked) told to the
   disk, in runs that are one piece on it; held meanwhile (reserved as
   hibernation's are: nothing takes them), counted as I/O (swapoff and
   hibernation wait). 0, or the disk's error */
static int discard_runs(struct area *a, uint64_t s0, uint64_t s1, int marked)
{
    int r = 0;
    for (uint64_t s = s0; s < s1 && r == 0 && !(marked && a->closing);) {   /* (a swapoff waits for no more) */
        struct zent *z = &a->ents[s];
        if (z->refs || (marked && !z->pend)) {
            s++;
            continue;
        }
        uint64_t e = s + 1;
        while (e < s1 && e - s < (1u << 20) && !a->ents[e].refs && (!marked || a->ents[e].pend) &&
               slot_sector(a, e) == slot_sector(a, e - 1) + PAGE_SIZE / 512)
            e++;
        for (uint64_t k = s; k < e; k++)
            a->ents[k].refs = SLOT_HIB;
        a->io++;
        r = blk_discard(a->bd, slot_sector(a, s), (e - s) * (PAGE_SIZE / 512));    /* (asleep) */
        for (uint64_t k = s; k < e; k++) {
            if (a->ents[k].pend) {
                a->ents[k].pend = 0;
                a->pend--;
            }
            a->ents[k].refs = 0;
        }
        if (--a->io == 0)               /* (after: swapoff frees the table once io is 0) */
            wakeup(&a->io);
        s = e;
    }
    return r;
}

static int wb_disc_want(void)
{
    if (wb_pause)
        return 0;
    for (int i = 0; i < SWAP_AREAS; i++)
        if (areas[i].on && !areas[i].closing && areas[i].dpages && areas[i].pend >= DISC_BATCH)
            return 1;
    return 0;
}

static int wb_want(void)
{
    if (wb_disc_want())
        return 1;
    if (!stage_ents || wb_pause)
        return 0;
    if (wb_force || !zswap_on)
        return 1;
    uint64_t hi = stage_max() / 100 * (uint64_t)zswap_accept;
    uint64_t lo = hi > stage_max() / 10 ? hi - stage_max() / 10 : 0;
    return stage_bytes > (wb_running ? lo : hi);
}

/* a run of a's staged slots written: how many (0: none to write) */
static int wb_area(struct area *a)
{
    uint64_t s0 = 0;
    for (uint64_t k = 0; k < a->slots && !s0; k++) {
        uint64_t s = (a->hand + k) % a->slots;
        if (s && a->ents[s].refs && a->ents[s].refs < SLOT_HIB && staged(a, &a->ents[s]))
            s0 = s;
    }
    if (!s0)
        return 0;
    uint32_t max = blk_max(a->bd) / (PAGE_SIZE / 512);
    if (max > WB_BATCH)
        max = WB_BATCH;
    uint32_t n = 0;
    uint64_t sec = slot_sector(a, s0);
    while (n < max && s0 + n < a->slots) {
        struct zent *z = &a->ents[s0 + n];
        if (!z->refs || z->refs >= SLOT_HIB || !staged(a, z) ||
            slot_sector(a, s0 + n) != sec + (uint64_t)n * (PAGE_SIZE / 512))
            break;
        if (zent_load(z, wb_buf + (uint64_t)n * PAGE_SIZE) < 0)
            break;
        z->refs++;                      /* (held under the write: a slot's page never changes while
                                           it is named, so it cannot be another page after it) */
        n++;
    }
    a->hand = s0 + (n ? n : 1);
    if (!n)
        return 0;
    a->io++;
    int r = blk_io(a->bd, sec, wb_buf, n * (PAGE_SIZE / 512), 1);       /* (asleep) */
    if (--a->io == 0)
        wakeup(&a->io);
    for (uint32_t k = 0; k < n; k++) {
        struct zent *z = &a->ents[s0 + k];
        if (r == 0 && z->refs > 1 && staged(a, z)) {
            ent_clear(a, z);            /* (on the disk now: its RAM back) */
            z->state = Z_DISK;
            zswpwb++;
        }
        slot_put(a, z);                 /* (ours; the last if the page came in meanwhile: the slot free) */
    }
    if (r < 0) {
        kprintf("swap: %u pages did not write to %s (%d): kept in RAM\n", n, a->name, r);
        return 0;
    }
    wb_progress++;
    wakeup(&wb_done);
    return (int)n;
}

static void wb_main(void *arg)
{
    (void)arg;
    for (;;) {
        if (!wb_want()) {
            wb_running = 0;
            wb_force = 0;
            wakeup(&wb_done);
            sleep_nointr(&wb_chan);
            continue;
        }
        wb_running = 1;
        int did = 0;
        for (int i = 0; i < SWAP_AREAS; i++) {
            struct area *a = &areas[i];
            if (a->on && !a->closing && a->dpages && a->pend >= DISC_BATCH && !wb_pause) {
                int r = discard_runs(a, 1, a->slots, 1);
                if (r == -EOPNOTSUPP || r == -EIO) {
                    a->dpages = 0;      /* (the disk cannot, or failed: no more of it) */
                    for (uint64_t k = 1; k < a->slots; k++)
                        a->ents[k].pend = 0;
                    a->pend = 0;
                }
                did++;
            }
        }
        for (int i = 0; i < SWAP_AREAS && wb_want(); i++)
            if (areas[i].on && !areas[i].closing && !areas[i].z && areas[i].staged)
                did += wb_area(&areas[i]);
        if (!did) {                     /* (nothing it could write: a while, then again) */
            wb_force = 0;
            wakeup(&wb_done);
            sleep_nointr_until(&wb_chan, ticks + HZ / 10);
        }
    }
}

/* out of memory: RAM held by pages on their way to a disk written out
   first. 1: some went (try again), 0: none to wait for */
int swap_wait(void)
{
    if (!stage_ents || !wb_thread || !current || current == wb_thread)
        return 0;
    uint64_t was = wb_progress;
    wb_force = 1;
    wakeup(&wb_chan);
    sleep_until(&wb_done, ticks + HZ / 5);
    return wb_progress != was;
}

/* /sys/module/zswap/parameters/NAME */
long zswap_param(int which, uint64_t off, void *buf, uint64_t n, int write)
{
    char t[32];
    int *v = which == ZS_ENABLED ? &zswap_on : which == ZS_MAX_POOL ? &zswap_pct :
             which == ZS_ACCEPT ? &zswap_accept : 0;
    if (!write) {
        if (which == ZS_ENABLED)
            ksnprintf(t, sizeof t, "%c\n", zswap_on ? 'Y' : 'N');
        else if (which == ZS_COMPRESSOR)
            ksnprintf(t, sizeof t, "lz4\n");
        else if (v)
            ksnprintf(t, sizeof t, "%d\n", *v);
        else
            return -EINVAL;
        return text_out(t, off, buf, n);
    }
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (off || n >= sizeof t)
        return -EINVAL;
    memcpy(t, buf, n);
    t[n] = 0;
    if (n && t[n - 1] == '\n')
        t[n - 1] = 0;
    if (which == ZS_COMPRESSOR)
        return strcmp(t, "lz4") ? -EINVAL : (long)n;
    if (which == ZS_ENABLED) {
        if (!strcmp(t, "Y") || !strcmp(t, "y") || !strcmp(t, "1"))
            zswap_on = 1;
        else if (!strcmp(t, "N") || !strcmp(t, "n") || !strcmp(t, "0"))
            zswap_on = 0;
        else
            return -EINVAL;
    } else {
        uint64_t x;
        if (!v || size_in(t, &x) < 0 || x > 100 || (which == ZS_MAX_POOL && x == 0))
            return -EINVAL;
        *v = (int)x;
    }
    wakeup(&wb_chan);
    return (long)n;
}

/* ---- swapon, swapoff, /proc/swaps ---- */
#define SWAP_FLAG_PREFER     0x8000
#define SWAP_FLAG_PRIO_MASK  0x7fff
#define SWAP_FLAG_DISCARD    0x10000
#define SWAP_FLAG_DISCARD_ONCE  0x20000
#define SWAP_FLAG_DISCARD_PAGES 0x40000
static int next_prio = -2;              /* (Linux's: areas without one get -2, -3, ...) */

static struct zram *zram_of(struct inode *ip)
{
    if ((ip->mode & S_IFMT) != S_IFBLK)
        return 0;
    for (int i = 0; i < ZRAM_DEVS; i++)
        if (zrams[i].d && zrams[i].d->rdev == ip->rdev)
            return &zrams[i];
    return 0;
}

extern int vm_soft_ok;                  /* (uvm.c: the arch keeps swap entries) */

int swap_holds(struct blkdev *d)
{
    for (int i = 0; i < SWAP_AREAS; i++) {
        struct blkdev *b = areas[i].on && !areas[i].z ? areas[i].bd : 0;
        if (b && (b == d || b->disk == d || d->disk == b))
            return 1;
    }
    return 0;
}

/* Linux's header: "SWAPSPACE2" at the page's end, version 1, last_page:
   the slots (1 .. last_page, within pages), or 0 */
#define HIB_SIG "RDYHIBER01"            /* (in "SWAPSPACE2"'s place: an image is in the area) */
struct hib_mark { char tag[8]; uint64_t start, len; };     /* (before the signature: the run table's sector, the room's sectors) */
#define HIB_MARK_AT (PAGE_SIZE - 10 - sizeof(struct hib_mark))
static uint64_t header_slots(const uint8_t *hdr, uint64_t pages)
{
    if (memcmp(hdr + PAGE_SIZE - 10, "SWAPSPACE2", 10) && memcmp(hdr + PAGE_SIZE - 10, HIB_SIG, 10))
        return 0;                       /* (an image nobody resumed from: the area as it is) */
    uint32_t version, last;
    memcpy(&version, hdr + 1024, 4);
    memcpy(&last, hdr + 1028, 4);
    if (version != 1 || last < 1)
        return 0;
    uint64_t slots = (uint64_t)last + 1 < pages ? (uint64_t)last + 1 : pages;
    if (slots > SLOTS_MAX)
        slots = SLOTS_MAX;              /* (the rest of a big disk not used) */
    return slots < 2 ? 0 : slots;
}

static void area_free_tables(struct area *ar)
{
    if (!ar->z && ar->ents)
        kpages_free(ar->ents, (ar->slots * sizeof *ar->ents + PAGE_SIZE - 1) / PAGE_SIZE);
    if (ar->sect)
        kpages_free(ar->sect, ar->sect_pages);
    if (ar->ip) {
        struct blkdev *d = ar->bd;
        if (ar->file)
            ar->ip->execs--;
        inode_drop(ar->ip);
        memset(ar, 0, sizeof *ar);
        if (d) {                        /* (a loop device told to go meanwhile goes now) */
            d->opens--;
            loop_open(d, -1);
        }
        return;
    }
    memset(ar, 0, sizeof *ar);
}

/* a file's pages' places on its disk (fiemap): each slot's sector, NO_SECT
   for a page not in one piece; -EINVAL: holes */
static int file_map(struct area *ar, struct inode *ip, uint64_t pages)
{
    ar->sect_pages = (pages * sizeof(uint64_t) + PAGE_SIZE - 1) / PAGE_SIZE;
    ar->sect = kpages_alloc(ar->sect_pages);
    if (!ar->sect)
        return -ENOMEM;
    for (uint64_t s = 0; s < pages; s++)
        ar->sect[s] = NO_SECT;
    struct fs_extent *ext = kmalloc(64 * sizeof *ext);
    if (!ext)
        return -ENOMEM;
    uint64_t at = 0, end = pages * PAGE_SIZE;
    int r = 0;
    while (at < end) {
        int last = 0;
        long k = ip->ops->fiemap(ip, at, end - at, ext, 64, &last);
        if (k < 0) {
            r = (int)k;
            break;
        }
        if (k == 0)
            break;
        for (long i = 0; i < k; i++) {
            struct fs_extent *x = &ext[i];
            if (x->logical > at) {
                r = -EINVAL;            /* (a hole: as Linux, "swapfile has holes") */
                break;
            }
            uint64_t xe = x->logical + x->length;
            for (uint64_t s = (x->logical + PAGE_SIZE - 1) / PAGE_SIZE; s < pages && (s + 1) * PAGE_SIZE <= xe; s++) {
                uint64_t ph = x->physical + (s * PAGE_SIZE - x->logical);
                if (ph % 512 == 0)
                    ar->sect[s] = ph / 512;
            }
            if (xe > at)
                at = xe;
        }
        if (r < 0 || last)
            break;
    }
    kfree(ext);
    if (!r && at < end)
        r = -EINVAL;
    return r;
}

long swap_on(const char *path, int flags)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (flags & ~(SWAP_FLAG_PREFER | SWAP_FLAG_PRIO_MASK | SWAP_FLAG_DISCARD | SWAP_FLAG_DISCARD_ONCE |
                  SWAP_FLAG_DISCARD_PAGES))
        return -EINVAL;
    if (!vm_soft_ok)
        return -EINVAL;                 /* (this arch keeps no swap entries yet) */
    struct inode *ip;
    int r = fs_lookup(current->cwd, path, &ip);
    if (r < 0)
        return r;
    int a = -1;
    for (int i = 0; i < SWAP_AREAS; i++) {
        if (areas[i].on && (areas[i].ip == ip || (areas[i].z && areas[i].z == zram_of(ip))))
            return -EBUSY;
        if (!areas[i].on && a < 0)
            a = i;
    }
    if (a < 0)
        return -EPERM;                  /* (Linux's answer past MAX_SWAPFILES) */
    struct area *ar = &areas[a];
    memset(ar, 0, sizeof *ar);
    static uint8_t hdr[PAGE_SIZE];
    uint64_t slots;
    struct zram *z = zram_of(ip);
    if (z) {
        if (!z->ents)
            return -EINVAL;
        if (zent_load(&z->ents[0], hdr) < 0)
            return -EIO;
        if (!(slots = header_slots(hdr, z->pages)))
            return -EINVAL;
        /* the device's pages past the header: swap's from now (what was there goes) */
        for (uint64_t s = 1; s < slots; s++) {
            if (z->ents[s].state != Z_EMPTY)
                z->stored--;
            zent_clear(&z->ents[s]);
            z->ents[s].refs = 0;
        }
        ar->z = z;
        ar->ents = z->ents;
        ksnprintf(ar->name, sizeof ar->name, "/dev/%s", z->d->name);
    } else {
        uint64_t pages;
        int type = (int)(ip->mode & S_IFMT);
        if (type == S_IFBLK) {
            ar->bd = blk_find(ip->rdev);
            if (!ar->bd)
                return -ENXIO;
            if (mount_uses(ar->bd))
                return -EBUSY;
            pages = ar->bd->sectors / (PAGE_SIZE / 512);
            ksnprintf(ar->name, sizeof ar->name, "/dev/%s", ar->bd->name);
        } else if (type == S_IFREG) {
            if (!ip->ops || !ip->ops->fiemap || !(ar->bd = blk_find(ip->dev)))
                return -EINVAL;         /* (a file on a disk only: its pages' places known) */
            if (ip->writers > 0)
                return -ETXTBSY;
            pages = ip->size / PAGE_SIZE;
            ar->file = 1;
            ksnprintf(ar->name, sizeof ar->name, "%s", path);
        } else
            return -EINVAL;
        if (ar->bd->readonly) {
            memset(ar, 0, sizeof *ar);
            return -EROFS;
        }
        if (pages < 2) {
            memset(ar, 0, sizeof *ar);
            return -EINVAL;
        }
        if (ar->file && (r = file_map(ar, ip, pages)) < 0) {
            area_free_tables(ar);
            return r;
        }
        if (slot_sector(ar, 0) == NO_SECT ||
            (r = blk_io(ar->bd, slot_sector(ar, 0), hdr, PAGE_SIZE / 512, 0)) < 0 ||
            !(slots = header_slots(hdr, pages))) {
            area_free_tables(ar);
            return r < 0 ? r : -EINVAL;
        }
        if (!memcmp(hdr + PAGE_SIZE - 10, HIB_SIG, 10)) {
            /* an image nobody resumed from (a boot without resume=): it
               goes for good before the area is used, else a later boot
               with resume= would take back a machine whose disks have
               changed since. Not written: no swapon */
            memset(hdr + HIB_MARK_AT, 0, sizeof(struct hib_mark));
            memcpy(hdr + PAGE_SIZE - 10, "SWAPSPACE2", 10);
            if ((r = blk_io(ar->bd, slot_sector(ar, 0), hdr, PAGE_SIZE / 512, 1)) < 0) {
                area_free_tables(ar);
                return r;
            }
            kprintf("rainyday: %s: a hibernation image nobody resumed from: dropped\n", ar->name);
        }
        if (!wb_buf && !(wb_buf = kpages_alloc(WB_BATCH))) {
            area_free_tables(ar);
            return -ENOMEM;
        }
        if (!wb_thread && !(wb_thread = kthread_create(wb_main, 0, "kswapd0", 0))) {
            area_free_tables(ar);
            return -ENOMEM;
        }
        uint64_t fr = (slots * sizeof(struct zent) + PAGE_SIZE - 1) / PAGE_SIZE;
        ar->ents = kpages_alloc(fr);
        if (!ar->ents) {
            area_free_tables(ar);
            return -ENOMEM;
        }
        memset(ar->ents, 0, fr * PAGE_SIZE);
        ar->slots = slots;              /* (area_free_tables' size from now) */
        for (uint64_t s = 1; s < slots; s++)
            if (slot_sector(ar, s) == NO_SECT) {
                ar->ents[s].refs = SLOT_BAD;
                ar->bad++;
            }
        if (ar->bad >= slots - 1) {
            area_free_tables(ar);
            return -EINVAL;
        }
        inode_hold(ip);
        ar->ip = ip;
        if (ar->file)
            ip->execs++;                /* (nobody writes it meanwhile: ETXTBSY) */
        /* the device held open (a file's too: after a lazy umount its
           filesystem is gone, but the file's blocks are still swap's, so
           a loop device under it must not let go of its file) */
        ar->bd->opens++;
        loop_open(ar->bd, 1);
    }
    /* the device's cached blocks: stale from now (swap writes around the
       cache); a write refused while it is swap (zram's) not kept dirty */
    struct blkdev *cd = z ? z->d : ar->file ? 0 : ar->bd;
    if (cd)
        bcache_drop_disk(cd);
    if (!z && (flags & SWAP_FLAG_DISCARD)) {
        /* as Linux: DISCARD alone is both; with ONCE or PAGES, that one */
        int once = !(flags & SWAP_FLAG_DISCARD_PAGES) || (flags & SWAP_FLAG_DISCARD_ONCE);
        ar->dpages = !(flags & SWAP_FLAG_DISCARD_ONCE) || (flags & SWAP_FLAG_DISCARD_PAGES);
        if (once) {
            int dr = discard_runs(ar, 1, slots, 0);
            if (dr < 0 && dr != -EOPNOTSUPP)
                kprintf("swap: %s: the discard at swapon failed (%d)\n", ar->name, dr);
        }
        if (!ar->bd->disk->discard)
            ar->dpages = 0;             /* (a disk that cannot be told: nothing marked) */
    }
    ar->on = 1;
    ar->slots = slots;
    ar->next = 1;
    ar->hand = 1;
    ar->prio = (flags & SWAP_FLAG_PREFER) ? (flags & SWAP_FLAG_PRIO_MASK) : next_prio--;
    if (z)
        z->swap = a + 1;
    changed(&swap_changes);
    return 0;
}

/* every page of area a back in: 0, or -ENOMEM, -EIO (those in so far stay
   in). A read from a disk sleeps: the address space looked up again after */
static int bring_back(int a)
{
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
    again:
        if (p->state == P_UNUSED || p->state == P_ZOMBIE || !p->mm)
            continue;
        struct mm *mm = p->mm;
        for (uint64_t va = vm_next_soft(mm->pml4, 0, USER_TOP); va < USER_TOP;
             va = vm_next_soft(mm->pml4, va + PAGE_SIZE, USER_TOP)) {
            uint64_t sv = vm_get_soft(mm->pml4, va);
            if (!sv || ((sv - 1) >> 32) != (uint64_t)a)
                continue;
            struct vma *v = uvm_find(p, va);
            if (!v) {                   /* (cannot be: munmap lets go of them) */
                vm_set_soft(mm->pml4, va, 0);
                swap_put(sv);
                continue;
            }
            int r = swap_in(p, va, sv);
            if (r == -ENOMEM && ext2_reclaim(256, 0))
                goto again;             /* (the page cache's clean pages first) */
            if (r < 0)
                return r;               /* (-ENOMEM: no room for it: swapoff says so) */
            if (p->mm != mm)
                goto again;
        }
    }
    return 0;
}

/* the area path names */
static int area_of(struct inode *ip)
{
    struct zram *z = zram_of(ip);
    for (int i = 0; i < SWAP_AREAS; i++)
        if (areas[i].on && ((z && areas[i].z == z) || (!areas[i].z && areas[i].ip == ip)))
            return i;
    return -1;
}

long swap_off(const char *path)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    struct inode *ip;
    int r = fs_lookup(current->cwd, path, &ip);
    int a = r < 0 ? -1 : area_of(ip);
    if (a < 0)                          /* (by /proc/swaps' name: a file whose filesystem was lazily unmounted) */
        for (int i = 0; i < SWAP_AREAS && a < 0; i++)
            if (areas[i].on && areas[i].file && !strcmp(areas[i].name, path))
                a = i;
    if (a < 0)
        return r < 0 ? r : -EINVAL;
    if (areas[a].closing)
        return -EINVAL;
    struct area *ar = &areas[a];
    ar->closing = 1;
    r = bring_back(a);
    while (ar->io)
        sleep_nointr(&ar->io);          /* (kswapd0's write, a fault's read) */
    uint64_t left = 0;
    for (uint64_t sl = 1; sl < ar->slots; sl++)
        left += ar->ents[sl].refs != 0 && ar->ents[sl].refs != SLOT_BAD;
    if (r < 0 || left) {
        ar->closing = 0;
        return r < 0 ? r : -EBUSY;
    }
    if (ar->z)
        ar->z->swap = 0;
    if (!ar->file)
        bcache_drop_disk(ar->z ? ar->z->d : ar->bd);    /* (what was cached of it: stale) */
    for (uint64_t sl = 1; sl < ar->slots; sl++)
        if (ar->ents[sl].refs != SLOT_BAD)
            ent_clear(ar, &ar->ents[sl]);
    area_free_tables(ar);               /* (on, closing: 0) */
    changed(&swap_changes);
    return 0;
}

long swap_proc_swaps(char *buf, uint64_t n)
{
    long len = 0;
    len += ksnprintf(buf, n, "Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n");
    for (int i = 0; i < SWAP_AREAS && len < (long)n; i++) {
        struct area *a = &areas[i];
        if (!a->on)
            continue;
        uint64_t size = (a->slots - 1 - a->bad) * 4, used = a->used * 4;
        char name[48];                  /* (Linux's: the name padded to 40; ksnprintf has no %*s) */
        int k = ksnprintf(name, sizeof name, "%s", a->name);
        while (k < 40)
            name[k++] = ' ';
        if (k == (int)strlen(a->name))
            name[k++] = ' ';
        name[k] = 0;
        len += ksnprintf(buf + len, n - (uint64_t)len, "%s%s\t%llu\t%s%llu\t%s%d\n", name,
                         a->file ? "file\t" : "partition", (unsigned long long)size, size < 10000000 ? "\t" : "",
                         (unsigned long long)used, used < 10000000 ? "\t" : "", a->prio);
    }
    return len < (long)n ? len : (long)n;
}

void swap_totals(uint64_t *total_kb, uint64_t *free_kb)
{
    uint64_t t = 0, u = 0;
    for (int i = 0; i < SWAP_AREAS; i++)
        if (areas[i].on) {
            t += areas[i].slots - 1 - areas[i].bad;
            u += areas[i].used;
        }
    *total_kb = t * 4;
    *free_kb = (t - u) * 4;
}

void swap_counts(uint64_t *in, uint64_t *out)
{
    *in = pswpin;
    *out = pswpout;
}

void swap_zcounts(uint64_t *zin, uint64_t *zout, uint64_t *wb)
{
    *zin = zswpin;
    *zout = zswpout;
    *wb = zswpwb;
}

/* VmSwap: mm's pages that are out */
uint64_t swap_pages_of(struct mm *mm)
{
    uint64_t n = 0;
    if (!swap_used || !mm)
        return 0;
    for (uint64_t va = vm_next_soft(mm->pml4, 0, USER_TOP); va < USER_TOP;
         va = vm_next_soft(mm->pml4, va + PAGE_SIZE, USER_TOP))
        n++;
    return n;
}

/* ---- hibernation's image in a swap area (0067, 0216 step 4): as Linux,
   written to slots that are free, the header's signature telling a boot
   where. One run of free slots (the longest), reserved meanwhile; seen
   through a block device of its own (hib_win: a partition nobody else
   sees), so the arch's writer and reader are those of a resume disk.
   kswapd0 stops first (none of its writes under way); pages that are out
   stay where they are, in RAM's image or in their slots ---- */
/* The image goes into up to HIB_EXTS runs of free slots, each one piece
   on the disk (a swap file's need not be one piece: ext2 puts its
   indirect blocks between), the longest kept. Their table is a page in
   the longest run's first slot; the header's mark says where it is and
   how long the image's room is. The window maps its sectors through the
   table, in order */
#define HIB_EXTS 255
struct hib_ext { uint64_t sect, len; };         /* sectors on rd (as slot_sector) */
static struct hib_ext hib_tab[HIB_EXTS + 1];    /* [0]: the count, the sectors in all (as on the disk) */
static uint64_t hib_slot[HIB_EXTS], hib_nslot[HIB_EXTS];   /* each run's slots (to free them) */
static struct area *hib_area;
static uint64_t hib_hs, hib_base;
static struct blkdev *hib_real;

static int header_io(struct blkdev *d, uint64_t hs, uint8_t *pg, int write)
{
    if (hs >= d->sectors || d->sectors - hs < PAGE_SIZE / 512)
        return -EINVAL;
    return blk_io(d, hs, pg, PAGE_SIZE / 512, write);
}

static int win_rw(struct blkdev *w, uint64_t s, void *buf, uint32_t n, int write)
{
    (void)w;
    uint8_t *p = buf;
    uint64_t at = 0;
    for (uint64_t i = 1; n && i <= hib_tab[0].sect; at += hib_tab[i].len, i++) {
        struct hib_ext *e = &hib_tab[i];
        if (s >= at + e->len)
            continue;
        uint64_t off = s - at, k = e->len - off;
        if (k > n)
            k = n;
        int r = hib_real->rw(hib_real, hib_base + e->sect + off, p, (uint32_t)k, write);
        if (r < 0)
            return r;
        p += k * 512, s += k, n -= (uint32_t)k;
    }
    return n ? -EIO : 0;
}

static int win_flush(struct blkdev *w)
{
    (void)w;
    return hib_real->flush(hib_real);
}

/* *win: a disk of its own, hib_tab's runs of rd one after the other */
static void window(struct blkdev *rd, struct blkdev *win)
{
    hib_real = rd->disk, hib_base = rd->start;
    memset(win, 0, sizeof *win);
    ksnprintf(win->name, sizeof win->name, "%s", rd->name);
    win->rdev = rd->rdev;
    win->disk = win;
    win->sectors = hib_tab[0].len;
    win->rw = win_rw;
    win->flush = hib_real->flush ? win_flush : 0;
    win->pm = hib_real->pm;
    win->max_sectors = hib_real->max_sectors;
    win->lbsize = hib_real->lbsize;
}

int swap_hib_begin(struct blkdev *rd, uint64_t hs, struct blkdev *win)
{
    static uint8_t pg[PAGE_SIZE];
    struct area *a = 0;
    for (int i = 0; i < SWAP_AREAS; i++)
        if (areas[i].on && !areas[i].z && areas[i].bd == rd &&
            (areas[i].file ? slot_sector(&areas[i], 0) == hs : hs == 0))
            a = &areas[i];              /* (a file's: its header where resume_offset says) */
    if (!a) {
        for (int i = 0; i < SWAP_AREAS; i++)
            if (areas[i].on && areas[i].bd == rd) {
                kprintf("rainyday: %s holds a swap area, but not at resume_offset=%llu\n", rd->name,
                        (unsigned long long)(hs / (PAGE_SIZE / 512)));
                return -EINVAL;         /* (a wrong offset: never the raw image over the disk) */
            }
        if (hs) {
            kprintf("rainyday: no swap file in use at %s's resume_offset=%llu\n", rd->name,
                    (unsigned long long)(hs / (PAGE_SIZE / 512)));
            return -EINVAL;
        }
        if (header_io(rd, hs, pg, 0) == 0 && (!memcmp(pg + PAGE_SIZE - 10, "SWAPSPACE2", 10) ||
                                              !memcmp(pg + PAGE_SIZE - 10, HIB_SIG, 10))) {
            kprintf("rainyday: %s is a swap area not in use: swapon it first\n", rd->name);
            return -EINVAL;             /* (not written over as a plain resume disk) */
        }
        return 0;
    }
    if (a->closing)
        return -EBUSY;
    wb_pause = 1;                       /* (kswapd0's writes done, none begun) */
    for (int busy = 1; busy;) {
        busy = 0;
        for (int i = 0; i < SWAP_AREAS; i++)
            busy |= areas[i].io != 0;
        if (busy)
            sleep_nointr_until(&wb_done, ticks + 1);
    }
    uint64_t n = 0;                     /* (runs of free slots, one piece on the disk each: the longest HIB_EXTS) */
    for (uint64_t s = 1; s < a->slots;) {
        if (a->ents[s].refs) {
            s++;
            continue;
        }
        uint64_t e = s + 1;
        while (e < a->slots && !a->ents[e].refs &&
               slot_sector(a, e) == slot_sector(a, e - 1) + PAGE_SIZE / 512)
            e++;
        uint64_t i = n;
        if (n < HIB_EXTS)
            n++;
        else {
            i = 0;
            for (uint64_t j = 1; j < n; j++)
                if (hib_nslot[j] < hib_nslot[i])
                    i = j;
            if (hib_nslot[i] >= e - s)
                i = n;
        }
        if (i < n)
            hib_slot[i] = s, hib_nslot[i] = e - s;
        s = e;
    }
    uint64_t total = 0, l = 0;
    for (uint64_t i = 0; i < n; i++) {
        total += hib_nslot[i];
        if (hib_nslot[i] > hib_nslot[l])
            l = i;
    }
    if (total < 257) {                  /* (1 MiB and the table: no room for any image) */
        wb_pause = 0;
        return -ENOSPC;
    }
    for (uint64_t i = 0; i < n; i++)
        hib_tab[i + 1] = (struct hib_ext){ slot_sector(a, hib_slot[i]), hib_nslot[i] * (PAGE_SIZE / 512) };
    uint64_t tab = hib_tab[l + 1].sect; /* (the table: the longest run's first slot) */
    hib_tab[l + 1].sect += PAGE_SIZE / 512, hib_tab[l + 1].len -= PAGE_SIZE / 512;
    hib_tab[0] = (struct hib_ext){ n, (total - 1) * (PAGE_SIZE / 512) };
    for (uint64_t i = 0; i < n; i++)
        for (uint64_t s = hib_slot[i]; s < hib_slot[i] + hib_nslot[i]; s++)
            a->ents[s].refs = SLOT_HIB;
    hib_area = a, hib_hs = hs;
    struct hib_mark m = { "RDYHIBX", tab, hib_tab[0].len };
    window(rd, win);
    /* the room's first page (the image's header) zeroed and on the disk
       before the mark: an older image left in these slots never looks
       whole under a new mark (power lost while this one is written) */
    memset(pg, 0, PAGE_SIZE);
    if (blk_io(rd, tab, hib_tab, PAGE_SIZE / 512, 1) < 0 || blk_io(win, 0, pg, PAGE_SIZE / 512, 1) < 0 ||
        (hib_real->flush && hib_real->flush(hib_real) < 0) || header_io(rd, hs, pg, 0) < 0 ||
        (memcpy(pg + HIB_MARK_AT, &m, sizeof m), memcpy(pg + PAGE_SIZE - 10, HIB_SIG, 10),
         header_io(rd, hs, pg, 1) < 0)) {
        for (uint64_t i = 0; i < n; i++)
            for (uint64_t s = hib_slot[i]; s < hib_slot[i] + hib_nslot[i]; s++)
                a->ents[s].refs = 0;
        hib_area = 0;
        wb_pause = 0;
        return -EIO;
    }
    kprintf("rainyday: the image into %s's free swap slots, %llu MiB in %llu pieces\n", rd->name,
            (unsigned long long)(hib_tab[0].len >> 11), (unsigned long long)n);
    return 1;
}

/* rd's header (at sector hs) as mkswap left it, the mark gone */
static void hib_unmark(struct blkdev *rd, uint64_t hs)
{
    static uint8_t pg[PAGE_SIZE];
    if (header_io(rd, hs, pg, 0) < 0 || memcmp(pg + PAGE_SIZE - 10, HIB_SIG, 10))
        return;
    memset(pg + HIB_MARK_AT, 0, sizeof(struct hib_mark));
    memcpy(pg + PAGE_SIZE - 10, "SWAPSPACE2", 10);
    if (header_io(rd, hs, pg, 1) < 0)
        kprintf("rainyday: %s: the swap signature not written back\n", rd->name);
}

/* after it (back from the image, or it failed): the slots free again */
void swap_hib_end(void)
{
    struct area *a = hib_area;
    if (a) {
        hib_unmark(a->bd, hib_hs);
        for (uint64_t i = 0; i < hib_tab[0].sect; i++)
            for (uint64_t s = hib_slot[i]; s < hib_slot[i] + hib_nslot[i]; s++)
                if (a->ents[s].refs == SLOT_HIB)
                    a->ents[s].refs = 0;
        hib_area = 0;
    }
    wb_pause = 0;
    wakeup(&wb_chan);
}

/* at boot: 1, rd's swap header says an image is in *win; 0: none */
int swap_hib_window(struct blkdev *rd, uint64_t hs, struct blkdev *win)
{
    static uint8_t pg[PAGE_SIZE];
    if (header_io(rd, hs, pg, 0) < 0 || memcmp(pg + PAGE_SIZE - 10, HIB_SIG, 10))
        return 0;
    struct hib_mark m;                  /* (all of it checked: a damaged header puts no window outside rd) */
    memcpy(&m, pg + HIB_MARK_AT, sizeof m);
    int ok = !memcmp(m.tag, "RDYHIBX", 8) && m.start <= rd->sectors - PAGE_SIZE / 512 &&
             blk_io(rd, m.start, hib_tab, PAGE_SIZE / 512, 0) == 0 &&
             hib_tab[0].sect && hib_tab[0].sect <= HIB_EXTS && hib_tab[0].len == m.len && m.len;
    uint64_t sum = 0;
    for (uint64_t i = 1; ok && i <= hib_tab[0].sect; i++) {
        struct hib_ext *e = &hib_tab[i];
        ok = e->len <= rd->sectors && e->sect <= rd->sectors - e->len;
        sum += e->len;
    }
    if (!ok || sum != m.len) {
        hib_unmark(rd, hs);
        return 0;
    }
    window(rd, win);
    return 1;
}

/* at boot, no image taken back from it: rd a swap area as before */
void swap_hib_clear(struct blkdev *rd, uint64_t hs)
{
    hib_unmark(rd, hs);
}

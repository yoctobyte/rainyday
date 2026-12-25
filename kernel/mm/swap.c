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

   Not taken: shared mappings (their file keeps them), device memory, huge
   pages, pages a device pinned (DMA, KVM's guests), copy-on-write pages
   still shared after a fork, and mlock's (VMA_LOCKED).

   Which pages: a clock over each address space, the accessed bit asked
   and cleared (vm_young): a page used since the last look is passed over
   once. Everything under the big lock; putting out never sleeps (RAM
   only), so a fault meanwhile cannot find a page half gone.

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
enum { Z_EMPTY, Z_ZERO, Z_FILL, Z_BLOB, Z_RAW };
struct zent {
    uint64_t loc;                       /* Z_FILL: the word; Z_BLOB: the blob; Z_RAW: the frame */
    uint32_t refs;                      /* a swap slot's: page table entries naming it (0: free) */
    uint8_t state;
};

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
        zram_reset(z);
        return (long)n;
    case ZA_MEM_LIMIT:
        if (size_in(t, &v) < 0)
            return -EINVAL;
        z->limit = (v + PAGE_SIZE - 1) / PAGE_SIZE;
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
    struct zram *z;                     /* its device's pages are its slots */
    uint64_t slots;                     /* 1 .. slots-1 usable (0 is the header) */
    uint64_t used;
    uint64_t next;                      /* where the search for a free slot starts */
    char name[64];
};
static struct area areas[SWAP_AREAS];
int swap_used;
static uint64_t pswpin, pswpout;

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
    return &areas[a].z->ents[s];
}

/* a free slot in the best area with one: its sv, or 0 */
static uint64_t slot_alloc(struct area **ap)
{
    struct area *best = 0;
    for (int i = 0; i < SWAP_AREAS; i++)
        if (areas[i].on && !areas[i].closing && areas[i].used < areas[i].slots - 1 &&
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
        if (best->z->ents[s].refs == 0) {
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

void swap_put(uint64_t sv)
{
    struct area *a;
    struct zent *e = ent_of(sv, &a);
    if (!e || !e->refs)
        return;
    if (--e->refs == 0) {
        zent_clear(e);
        a->used--;
        a->z->stored--;
    }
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

/* the page named by sv back at p's va, mapped with flags (the fault's):
   0, -ENOMEM (no frame: the caller makes room and tries again), -EIO */
int swap_in(struct proc *p, uint64_t va, uint64_t sv, uint64_t flags)
{
    struct zent *e = ent_of(sv, 0);
    if (!e)
        return -EIO;
    uint64_t pa = frame_alloc_at(va);
    if (!pa)
        return -ENOMEM;
    if (memcg_charge(p, pa, 1, MEMCG_ANON, MEMCG_WAIT) < 0) {
        frame_free(pa);
        return -ENOMEM;
    }
    if (zent_load(e, P2V(pa)) < 0) {
        frame_free(pa);
        return -EIO;
    }
    vm_set_soft(p->mm->pml4, va, 0);
    if (vm_map(p->mm->pml4, va, pa, flags) < 0) {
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
    if (!(e & PTE_P) || vm_is_huge(pml4, va))
        return 0;
    uint64_t pa = PTE_ADDR(e);
    if (pa == frame_kept || !frame_is_ram(pa) || frame_refs(pa) != 1 || frame_pins(pa))
        return 0;
    /* pass 0: pages not used since the last look; 1: any (pass 0 cleared
       the bits); 2: below a cgroup's memory.low too */
    if (!memcg_reclaimable(of, pa, pass == 2))
        return 0;
    if (vm_young(pml4, va) && pass == 0)
        return 0;                       /* (used lately: another chance) */
    (void)v;
    struct area *a;
    uint64_t sv = slot_alloc(&a);
    if (!sv)
        return -1;
    struct zent *z = &a->z->ents[(sv - 1) & 0xFFFFFFFFu];
    vm_unmap(pml4, va);
    tlb_defer_now();                    /* (no thread writes it through an old translation now) */
    uint64_t spare = pa;
    if (zent_store(z, P2V(pa), &spare, a->z->limit) < 0) {
        vm_map(pml4, va, pa, e & (PTE_U | PTE_W | PTE_NX));   /* (put back as it was) */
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
        return -1;
    }
    z->refs = 1;
    a->used++;
    a->z->stored++;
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
        any |= areas[i].on && !areas[i].closing && areas[i].used < areas[i].slots - 1;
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
            for (struct vma *v = p->mm->vmas; v && got < want; v = v->next) {
                if (!may_scan(v))
                    continue;
                for (uint64_t va = vm_next(p->mm->pml4, v->start, v->end); va < v->end && got < want;
                     va = vm_next(p->mm->pml4, va + PAGE_SIZE, v->end)) {
                    int r = page_out(p, v, va, of, pass);
                    if (r < 0)
                        return got;
                    got += (uint64_t)r;
                }
            }
            if (got >= want)
                scan_from = (i + 1) % proc_hi;
        }
    }
    return got;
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
    struct zram *z = zram_of(ip);
    if (!z)
        return -EINVAL;                 /* (zram only, for now: a disk or a file, ticket 0216's next step) */
    if (z->swap)
        return -EBUSY;
    if (!z->ents)
        return -EINVAL;
    /* Linux's header: "SWAPSPACE2" at the page's end, version 1, last_page */
    static uint8_t hdr[PAGE_SIZE];
    if (zent_load(&z->ents[0], hdr) < 0)
        return -EIO;
    if (memcmp(hdr + PAGE_SIZE - 10, "SWAPSPACE2", 10))
        return -EINVAL;
    uint32_t version, last;
    memcpy(&version, hdr + 1024, 4);
    memcpy(&last, hdr + 1028, 4);
    if (version != 1 || last < 1)
        return -EINVAL;
    uint64_t slots = (uint64_t)last + 1 < z->pages ? (uint64_t)last + 1 : z->pages;
    if (slots < 2)
        return -EINVAL;
    int a = -1;
    for (int i = 0; i < SWAP_AREAS; i++)
        if (!areas[i].on) {
            a = i;
            break;
        }
    if (a < 0)
        return -EPERM;                  /* (Linux's answer past MAX_SWAPFILES) */
    /* the device's pages past the header: swap's from now (what was there goes) */
    for (uint64_t s = 1; s < slots; s++) {
        if (z->ents[s].state != Z_EMPTY)
            z->stored--;
        zent_clear(&z->ents[s]);
        z->ents[s].refs = 0;
    }
    struct area *ar = &areas[a];
    memset(ar, 0, sizeof *ar);
    ar->on = 1;
    ar->z = z;
    ar->slots = slots;
    ar->next = 1;
    ar->prio = (flags & SWAP_FLAG_PREFER) ? (flags & SWAP_FLAG_PRIO_MASK) : next_prio--;
    ksnprintf(ar->name, sizeof ar->name, "/dev/%s", z->d->name);
    z->swap = a + 1;
    changed(&swap_changes);
    return 0;
}

/* every page of area a back in: 0, or -ENOMEM (those in so far stay in) */
static int bring_back(int a)
{
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED || p->state == P_ZOMBIE || !p->mm)
            continue;
        for (struct vma *v = p->mm->vmas; v; v = v->next) {
            uint64_t pml4 = p->mm->pml4;
            for (uint64_t va = vm_next_soft(pml4, v->start, v->end); va < v->end;
                 va = vm_next_soft(pml4, va + PAGE_SIZE, v->end)) {
                uint64_t sv = vm_get_soft(pml4, va);
                if (!sv || ((sv - 1) >> 32) != (uint64_t)a)
                    continue;
                uint64_t fl = (v->prot ? PTE_U : 0) | ((v->prot & PROT_WRITE) ? PTE_W : 0) |
                              ((v->prot & PROT_EXEC) ? 0 : PTE_NX);
                int r = swap_in(p, va, sv, fl);
                if (r < 0)
                    return r;           /* (-ENOMEM: no room for it: swapoff says so) */
            }
        }
    }
    return 0;
}

long swap_off(const char *path)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    struct inode *ip;
    int r = fs_lookup(current->cwd, path, &ip);
    if (r < 0)
        return r;
    struct zram *z = zram_of(ip);
    if (!z || !z->swap)
        return -EINVAL;
    int a = z->swap - 1;
    areas[a].closing = 1;
    r = bring_back(a);
    uint64_t left = 0;
    for (uint64_t sl = 1; sl < areas[a].slots; sl++)
        left += z->ents[sl].refs != 0;
    if (r < 0 || left) {
        areas[a].closing = 0;
        return r < 0 ? r : -EBUSY;
    }
    areas[a].on = 0;
    areas[a].closing = 0;
    z->swap = 0;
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
        uint64_t size = (a->slots - 1) * 4, used = a->used * 4;
        char name[48];                  /* (Linux's: the name padded to 40; ksnprintf has no %*s) */
        int k = ksnprintf(name, sizeof name, "%s", a->name);
        while (k < 40)
            name[k++] = ' ';
        if (k == (int)strlen(a->name))
            name[k++] = ' ';
        name[k] = 0;
        len += ksnprintf(buf + len, n - (uint64_t)len, "%s%s\t%llu\t%s%llu\t%s%d\n", name,
                         "partition", (unsigned long long)size, size < 10000000 ? "\t" : "",
                         (unsigned long long)used, used < 10000000 ? "\t" : "", a->prio);
    }
    return len < (long)n ? len : (long)n;
}

void swap_totals(uint64_t *total_kb, uint64_t *free_kb)
{
    uint64_t t = 0, u = 0;
    for (int i = 0; i < SWAP_AREAS; i++)
        if (areas[i].on) {
            t += areas[i].slots - 1;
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

/* Rainyday: physical frame allocator. Free frames are kept in two ways,
   both threaded through the free frames themselves (the direct map):
   - a list of single frames, doubly linked (any one taken out at once),
     of 2 MiB blocks partly in use;
   - a pool of whole free blocks (2 MiB, aligned), which frame_alloc breaks
     only when the list is empty, and frame_alloc_huge hands out whole
     (transparent huge pages, ticket 0107). A frame freed that makes its
     block whole moves the block back to the pool, so single pages fill
     the holes of blocks in use first and whole blocks stay whole: a
     buddy allocator of two orders. */
#include "../pstore.h"
#include "../mm.h"
#include "../kprintf.h"
#include "../multiboot.h"
#include "../lib/string.h"
#include "../panic.h"
#include "../memcg.h"

int zero_watch_on;                       /* (mm.h) */

struct free_frame {
    struct free_frame *next, *prev;
};

static struct free_frame lists[ARCH_PAGE_COLOURS];     /* the single frames, by colour (mm.h; most arches: one) */
static uint64_t nlist[ARCH_PAGE_COLOURS];       /* how many (where there are colours) */
#ifndef colour_mask
uint32_t colour_mask;
#endif
static uint64_t free_count;             /* all free frames: the list's and the pool's */

#define BLOCK_FRAMES (HUGE_SIZE / PAGE_SIZE)    /* 2 MiB; riscv32: 4 */
static uint16_t *blkfree;               /* each block's free frames (all: whole, in the pool) */
static uint8_t *pooled;                 /* each block's: in the pool (its frames off the list) */
static uint32_t *pool;                  /* the pool: block numbers, a stack */
static uint64_t npool, nblocks;
static uint64_t total_count;
/* The last frames are the kernel's own: what it allocates in a system call
   (a pipe, a stack, page tables) does not reclaim and would fail, while a
   program's page that is refused has its fault reclaim (oom_kill: the page
   cache, then swap) and try again. 1/32 of the RAM, 16 MiB at most; none on a
   machine under 64 MiB, whose RAM is its programs' */
static uint64_t kernel_reserve;

uint64_t frames_low;                    /* below it the page cache gives back (ext2.c; 0: it is left alone) */

/* users of each frame: a frame shared between a file and the programs
   running it (or parent and child) goes back to the free list with its
   last user */
static uint32_t *refs;              /* (32 bits: 16 wrapped at 65,536 maps of one page; ticket 0018) */

/* of those users, the ones a device reaches it through (VFIO_IOMMU_MAP_DMA):
   a pinned page is not copied away from its device on a write, and fork
   gives the child a copy of its own (ticket 0056) */
static uint16_t *pins;

/* the cgroup a frame is counted in (memcg.c's number; 0: none) */
static uint16_t *owner;
#ifndef ARCH_DIRECT_MAP_GROWS
static uint16_t owner_bss[MEMCG ? RAM_SIZE / PAGE_SIZE : 1];
#endif

/* the frames that are RAM this allocator was given; anything else (a
   framebuffer or other device memory mapped into a process) is never
   counted or freed, so every path that drops a mapping is safe for it */
static uint8_t *ram;

/* refs and ram cover RAM_BASE..+nframes pages. An arch whose RAM_SIZE is
   only a limit (x86-64: ARCH_DIRECT_MAP_GROWS) has them sized from the
   memory map and placed in RAM; a small one has them in its bss. */
static uint64_t nframes;
#ifndef ARCH_DIRECT_MAP_GROWS
static uint32_t refs_bss[RAM_SIZE / PAGE_SIZE];
static uint16_t pins_bss[RAM_SIZE / PAGE_SIZE];
static uint8_t ram_bss[RAM_SIZE / PAGE_SIZE / 8];
static uint16_t blkfree_bss[RAM_SIZE / PAGE_SIZE / BLOCK_FRAMES + 1];
static uint8_t pooled_bss[RAM_SIZE / PAGE_SIZE / BLOCK_FRAMES + 1];
static uint32_t pool_bss[RAM_SIZE / PAGE_SIZE / BLOCK_FRAMES + 1];
#endif

static uint64_t fi(uint64_t pa)         /* the frame's index */
{
    return (pa - RAM_BASE) / PAGE_SIZE;
}

static int is_ram(uint64_t pa)
{
    uint64_t i = fi(pa);
    return i < nframes && (ram[i / 8] >> (i % 8) & 1);
}

static void give(uint64_t pa)           /* a RAM frame joins the allocator */
{
    uint64_t i = fi(pa);
    ram[i / 8] |= (uint8_t)(1 << (i % 8));
    refs[i] = 1;                        /* (its one user lets it go: a free of a count of 0 is refused) */
    frame_free(pa);
}

/* the arch's bulk memory (PSRAM on the ESP32-S3: asm/layout.h), page by
   page: its own allocator and users counts */
#ifdef ARCH_BULK_MEMORY
static uint16_t *bulk_refs(uint64_t pa)
{
    return is_ram(pa) ? 0 : arch_bulk_refs((uint32_t)pa);
}
#else
static uint16_t *bulk_refs(uint64_t pa)
{
    (void)pa;
    return 0;
}
#endif

/* ---- the free list and the pool ---- */

static unsigned colour(uint64_t a)
{
    return (unsigned)(a / PAGE_SIZE) & colour_mask;
}

static void lists_init(void)
{
    for (unsigned c = 0; c < ARCH_PAGE_COLOURS; c++) {
        lists[c].next = lists[c].prev = &lists[c];
        nlist[c] = 0;
    }
}

static void list_add(uint64_t pa)       /* at the head: the next frame_alloc's */
{
    struct free_frame *f = P2V(pa), *h = &lists[colour(pa)];
    f->next = h->next;
    f->prev = h;
    h->next->prev = f;
    h->next = f;
    if (ARCH_PAGE_COLOURS > 1)
        nlist[colour(pa)]++;
}

static void list_del(uint64_t pa)
{
    struct free_frame *f = P2V(pa);
    f->prev->next = f->next;
    f->next->prev = f->prev;
    if (ARCH_PAGE_COLOURS > 1)
        nlist[colour(pa)]--;
}

/* a whole free block's frames off the list, into the pool */
static void pool_block(uint64_t b)
{
    for (uint64_t i = b * BLOCK_FRAMES; i < (b + 1) * BLOCK_FRAMES; i++)
        list_del(RAM_BASE + i * PAGE_SIZE);
    pooled[b] = 1;
    pool[npool++] = (uint32_t)b;
}

/* a pooled block broken: its frames onto the list (its lowest first out) */
static void unpool_block(uint64_t b)
{
    for (uint64_t k = 0; k < npool; k++)
        if (pool[k] == b) {
            pool[k] = pool[--npool];
            break;
        }
    pooled[b] = 0;
    for (uint64_t i = (b + 1) * BLOCK_FRAMES; i-- > b * BLOCK_FRAMES; )
        list_add(RAM_BASE + i * PAGE_SIZE);
}

/* the list empty: the last pooled block broken; 0 if none */
static int unpool(void)
{
    if (!npool)
        return 0;
    unpool_block(pool[npool - 1]);
    return 1;
}

/* a frame without users joins the free frames (refs already 0) */
static void put_free(uint64_t pa)
{
    uint64_t b = fi(pa) / BLOCK_FRAMES;
    list_add(pa);
    free_count++;
    if (++blkfree[b] == BLOCK_FRAMES)
        pool_block(b);
}

/* a free frame on the list taken (refs set by the caller) */
static void take_free(uint64_t pa)
{
    list_del(pa);
    free_count--;
    blkfree[fi(pa) / BLOCK_FRAMES]--;
}

/* a whole 2 MiB block, aligned, zeroed, each frame with one user (and freed
   one by one like any other); 0 if the pool is empty (no compaction) */
uint64_t frame_alloc_huge(void)
{
    if (!npool || free_count < kernel_reserve + BLOCK_FRAMES)
        return 0;
    uint64_t b = pool[--npool];
    pooled[b] = 0;
    blkfree[b] = 0;
    free_count -= BLOCK_FRAMES;
    uint64_t lo = RAM_BASE + b * BLOCK_FRAMES * PAGE_SIZE;
    for (uint64_t i = 0; i < BLOCK_FRAMES; i++)
        refs[b * BLOCK_FRAMES + i] = 1;
    memset(P2V(lo), 0, BLOCK_FRAMES * PAGE_SIZE);
    if (free_count < frames_low)
        ext2_cache_low();
    return lo;
}

/* n frames are nobody's any more: no longer counted in a cgroup */
static void disown(uint64_t i, uint64_t n)
{
    if (!MEMCG)
        return;
    for (uint64_t end = i + n; i < end;) {
        uint16_t o = owner[i];
        uint64_t k = i;
        while (k < end && owner[k] == o)
            owner[k++] = 0;
        if (o)
            memcg_uncharge(o, k - i);
        i = k;
    }
}

void frame_own(uint64_t pa, uint16_t o)
{
    if (MEMCG && is_ram(pa))
        owner[fi(pa)] = o;
}

uint16_t frame_owner(uint64_t pa)
{
    return MEMCG && is_ram(pa) ? owner[fi(pa)] : 0;
}

/* a huge page's 512 frames each losing a user (an unmap): a block whose
   every frame had that one user alone goes back to the pool at once (not
   onto the list and off it again); else one by one */
void frames_free_huge(uint64_t pa)
{
    uint64_t i0 = fi(pa), b = i0 / BLOCK_FRAMES;
    int whole = is_ram(pa) && !(i0 % BLOCK_FRAMES) && blkfree[b] == 0;
    for (uint64_t i = i0; whole && i < i0 + BLOCK_FRAMES; i++)
        whole = refs[i] == 1 && RAM_BASE + i * PAGE_SIZE != frame_kept;
    if (!whole) {
        for (uint64_t k = 0; k < BLOCK_FRAMES; k++)
            frame_free(pa + k * PAGE_SIZE);
        return;
    }
    disown(i0, BLOCK_FRAMES);
    for (uint64_t i = i0; i < i0 + BLOCK_FRAMES; i++)
        refs[i] = 0;
    blkfree[b] = BLOCK_FRAMES;
    free_count += BLOCK_FRAMES;
    pooled[b] = 1;
    pool[npool++] = (uint32_t)b;
}

uint64_t frames_huge_free(void)         /* whole blocks in the pool */
{
    return npool;
}

uint64_t frame_kept;                    /* a frame never freed: the zero page (mm/uvm.c) */

void frame_ref(uint64_t pa)
{
    /* A count that wrapped would free a frame still mapped. A full one
       sticks instead (frame_free leaves it): the page is never freed, a
       leak, not a hole (ticket 0018). 32 bits cannot fill in practice;
       the bulk pages' 16 bits (no MMU) could. */
    uint16_t *b = bulk_refs(pa);
    if (b) {
        if (*b != 0xFFFF)
            (*b)++;
    } else if (is_ram(pa)) {
        if (refs[fi(pa)] != 0xFFFFFFFFu)
            refs[fi(pa)]++;
    }
}

/* a user that is a device's: frame_unpin drops it. A full count sticks
   (pinned for good), as refs do. */
void frame_pin(uint64_t pa)
{
    frame_ref(pa);
    if (is_ram(pa) && pins[fi(pa)] != 0xFFFF)
        pins[fi(pa)]++;
}

void frame_unpin(uint64_t pa)
{
    if (is_ram(pa) && pins[fi(pa)] && pins[fi(pa)] != 0xFFFF)
        pins[fi(pa)]--;
    frame_free(pa);
}

int frame_pins(uint64_t pa)
{
    return is_ram(pa) ? pins[fi(pa)] : 0;
}

int frame_is_ram(uint64_t pa)
{
    return is_ram(pa) || bulk_refs(pa) != 0;
}

int frame_refs(uint64_t pa)
{
    uint16_t *b = bulk_refs(pa);
    return b ? *b : is_ram(pa) ? refs[fi(pa)] : 1;
}

void frame_free(uint64_t pa)
{
#ifdef ARCH_BULK_MEMORY
    uint16_t *b = bulk_refs(pa);
    if (b) {
        if (*b == 0xFFFF)
            return;                     /* (stuck: see frame_ref) */
        if (*b > 1) {
            (*b)--;
            return;
        }
        *b = 0;
        arch_bulk_free((uint32_t)pa, PAGE_SIZE);
        return;
    }
#endif
    if (!is_ram(pa))
        return;
    uint32_t *r = &refs[fi(pa)];
    if (*r == 0xFFFFFFFFu)
        return;                         /* (stuck: see frame_ref) */
    if (*r > 1) {
        (*r)--;
        return;
    }
    if (*r == 0) {
        /* a free frame freed again: on the free list twice, it would be
           given to two users (ticket 0109). Refused, and said once */
        static int said;
        if (!said++)
            kprintf("pmm: frame %p freed twice (from %p)\n", (void *)(uintptr_t)pa, __builtin_return_address(0));
        return;
    }
    if (pa == frame_kept) {
        /* the zero page's last reference is the kernel's own: a free here
           is one too many somewhere (ticket 0109). Kept, and said once */
        static int said;
        if (!said++)
            kprintf("pmm: the zero page freed once too often (from %p)\n", __builtin_return_address(0));
        return;
    }
    *r = 0;
    disown(fi(pa), 1);
    put_free(pa);
}

static uint64_t alloc(unsigned c)       /* of colour c */
{
#ifdef ARCH_BULK_MEMORY
    if (free_count <= BULK_SRAM_RESERVE) {
        uint32_t b = arch_bulk_alloc(PAGE_SIZE);   /* (zeroed) */
        if (b) {
            *arch_bulk_refs(b) = 1;
            return V2P((void *)(unsigned long)b);
        }
    }
#endif
    if (lists[c].next == &lists[c] && !unpool())
        return 0;
    struct free_frame *f = lists[c].next;
    take_free(V2P(f));
    if (refs[fi(V2P(f))]) {
        /* on the free list yet someone's: given out twice (ticket 0109) */
        static int said;
        if (!said++)
            kprintf("pmm: frame %p on the free list with %u users\n", (void *)(uintptr_t)V2P(f), refs[fi(V2P(f))]);
        return alloc(c);
    }
    memset(f, 0, PAGE_SIZE);
    refs[fi(V2P(f))] = 1;
    if (free_count < frames_low)
        ext2_cache_low();
    return V2P(f);
}

uint64_t frame_alloc(void)
{
    unsigned c = 0;                     /* (the colour with the most: they stay about even) */
    for (unsigned i = 1; i <= colour_mask; i++)
        if (nlist[i] > nlist[c])
            c = i;
    return alloc(c);
}

uint64_t frame_alloc_user(uint64_t va)
{
    return free_count <= kernel_reserve ? 0 : alloc(colour(va));
}

uint64_t frame_alloc_at(uint64_t va)
{
    return alloc(colour(va));
}

/* n frames in a row, the first aligned to align bytes (a power of two),
   zeroed, each with one user and freed one by one like any other: memory
   a device reaches by its physical address (hugepages, DMA rings). Rare,
   so a search of all memory and one walk of the free list will do. */
uint64_t frames_alloc_contig(uint64_t n, uint64_t align)
{
    uint64_t step = align > PAGE_SIZE ? align / PAGE_SIZE : 1;
    if (step <= colour_mask)
        step = colour_mask + 1;         /* (the i-th of the colour of a file's i-th) */
    /* (a page table's two pages, at every fork with kpti: on from the last
       found, not past all that is in use below; once round) */
    static uint64_t hint;
    int pair = n == 2 && align == 8192;
    uint64_t from = pair && hint >= step ? hint / step * step : step;
again:
    for (uint64_t first = from; first + n <= nframes; first += step) {
        uint64_t i = 0;
        while (i < n && is_ram(RAM_BASE + (first + i) * PAGE_SIZE) && refs[first + i] == 0)
            i++;
        if (i < n) {                    /* (the next start past the one in use) */
            first = (first + i) / step * step;
            continue;
        }
        uint64_t lo = RAM_BASE + first * PAGE_SIZE, hi = lo + n * PAGE_SIZE;
        for (uint64_t pa = lo; pa < hi; pa += PAGE_SIZE) {
            uint64_t b = fi(pa) / BLOCK_FRAMES;
            if (pooled[b])
                unpool_block(b);        /* (its frames on the list, to be taken from it) */
            take_free(pa);
            refs[fi(pa)] = 1;
        }
        memset(P2V(lo), 0, n * PAGE_SIZE);
        if (pair)
            hint = first;
        return lo;
    }
    if (from != step) {
        from = step;
        goto again;
    }
    return 0;
}

/* hibernation (ticket 0067): is this page of RAM part of the machine's
   state, for an image to keep: the allocator's with users, or RAM it does
   not manage (the kernel image, its own arrays, low memory, boot modules).
   Its free frames are not kept: pmm_rebuild makes their list again. */
int frame_in_image(uint64_t pa)
{
    return !is_ram(pa) || refs[fi(pa)] != 0;
}

/* the free list made again from the users counts (after an image came
   back, whose free frames hold anything): every RAM frame without users,
   but those skip names (0: none), lowest first */
void pmm_rebuild(int (*skip)(uint64_t pa))
{
    lists_init();
    free_count = 0;
    npool = 0;
    for (uint64_t b = 0; b < nblocks; b++)
        blkfree[b] = 0, pooled[b] = 0;
    for (uint64_t i = nframes; i-- > 0; ) {
        uint64_t pa = RAM_BASE + i * PAGE_SIZE;
        if (!(ram[i / 8] >> (i % 8) & 1) || refs[i] || (skip && skip(pa)))
            continue;
        put_free(pa);
    }
}

const char *pmm_audit(int walk)
{
    uint64_t n = 0, without = 0;
    /* the list itself (a miss per frame: ~0.1 s for a GiB, so only when
       asked); the count below catches a double free on its own (the frame
       pushed again: one more on the list, none more without users) */
    for (unsigned c = 0; walk && c <= colour_mask; c++)
    for (struct free_frame *f = lists[c].next; f != &lists[c]; f = f->next) {
        uint64_t pa = V2P(f);
        if (!is_ram(pa))
            return "pmm: a frame on the free list is not RAM";
        if (refs[fi(pa)])
            return "pmm: a frame on the free list has users";
        if (colour(pa) != c)
            return "pmm: a frame on another colour's free list";
        if (f->next->prev != f)
            return "pmm: the free list's links disagree";
        if (pooled[fi(pa) / BLOCK_FRAMES])
            return "pmm: a frame on the free list is in a pooled block";
        if (++n > free_count)
            return "pmm: the free list is longer than its count (a frame on it twice: a double free)";
    }
    if (walk)
        for (uint64_t k = 0; k < npool; k++) {
            uint64_t b = pool[k];
            if (!pooled[b] || blkfree[b] != BLOCK_FRAMES)
                return "pmm: a pooled block not whole";
            for (uint64_t i = b * BLOCK_FRAMES; i < (b + 1) * BLOCK_FRAMES; i++)
                if (refs[i])
                    return "pmm: a pooled block's frame has users";
            n += BLOCK_FRAMES;
        }
    if (walk && n != free_count)
        return "pmm: the free list and the pool are shorter than their count";
    for (uint64_t i = 0; i < nframes; i++) {
        if (!(ram[i / 8] >> (i % 8) & 1))
            continue;
        without += refs[i] == 0;
        if (pins[i] != 0xFFFF && pins[i] > refs[i])
            return "pmm: a frame has more device pins than users";
    }
    if (without != free_count)
        return "pmm: a frame without users is not on the free list (lost, or freed twice)";
    return 0;
}

int64_t frame_index(uint64_t pa)
{
    return is_ram(pa) ? (int64_t)fi(pa) : -1;
}

uint64_t frames_indexed(void)
{
    return nframes;
}

uint64_t frames_free(void)
{
#ifdef ARCH_BULK_MEMORY
    return free_count + arch_bulk_free_bytes() / PAGE_SIZE;
#else
    return free_count;
#endif
}

uint64_t frames_total(void)
{
#ifdef ARCH_BULK_MEMORY
    return total_count + arch_bulk_total_bytes() / PAGE_SIZE;
#else
    return total_count;
#endif
}

static int in_module(uint64_t pa);

/* a page of a boot module (not yet released), the initramfs's file data
   where it lies: one user, as frame_alloc's, freed as any when that goes
   (pmm_release then passes it) */
int frame_adopt(uint64_t pa)
{
    uint64_t i = fi(pa);
    if ((pa & (PAGE_SIZE - 1)) || i >= nframes || is_ram(pa) || !in_module(pa))
        return -1;
    ram[i / 8] |= (uint8_t)(1 << (i % 8));
    refs[i] = 1;
    total_count++;
    return 0;
}

void pmm_release(uint64_t lo, uint64_t hi)
{
    lo = PAGE_ROUND_UP(lo);
    hi = PAGE_ROUND_DOWN(hi);
    for (uint64_t pa = hi; pa > lo; pa -= PAGE_SIZE) {
        if (fi(pa - PAGE_SIZE) >= nframes || is_ram(pa - PAGE_SIZE) || pstore_holds(pa - PAGE_SIZE))
            continue;                   /* (not RAM: a module in flash; or adopted, a file's) */
        give(pa - PAGE_SIZE);
        total_count++;
    }
}

static int in_module(uint64_t pa)
{
    for (int i = 0; i < boot.nmods; i++)
        if (pa + PAGE_SIZE > PAGE_ROUND_DOWN(boot.mods[i].start) && pa < PAGE_ROUND_UP(boot.mods[i].end))
            return 1;
    return 0;
}

#ifndef ARCH_DIRECT_MAP_GROWS
static int early_taken(uint64_t pa)
{
    (void)pa;
    return 0;
}
#else
/* Memory for the allocator's own tables (and the direct map's) before it
   runs: the first RAM at or past early_next that holds the bytes in a
   row, misses the modules and lies within the direct map's reach. What
   it steps over (a region's tail too short) is given out as usual; what
   it took is kept in taken[], a few ranges as allocations follow on. */
static uint64_t early_next, early_reach = DIRECT_MAP_SIZE;
static struct { uint64_t lo, hi; } taken[8];
static int ntaken;

static int early_taken(uint64_t pa)
{
    for (int i = 0; i < ntaken; i++)
        if (pa >= taken[i].lo && pa < taken[i].hi)
            return 1;
    return 0;
}

static int fits(uint64_t c, uint64_t bytes)     /* in one RAM region */
{
    for (int i = 0; i < boot.nmmap; i++) {
        const struct boot_region *e = &boot.mmap[i];
        if (e->type == 1 && c >= e->addr && c + bytes <= PAGE_ROUND_DOWN(e->addr + e->len))
            return 1;
    }
    return 0;
}

void *pmm_early_alloc(uint64_t bytes)
{
    bytes = PAGE_ROUND_UP(bytes);
    uint64_t c = early_next;
    for (;;) {
        if (c + bytes > early_reach)
            panic("no memory for the page allocator's tables");
        int moved = 0;
        for (int i = 0; i < boot.nmods; i++)
            if (c < PAGE_ROUND_UP(boot.mods[i].end) && c + bytes > PAGE_ROUND_DOWN(boot.mods[i].start)) {
                c = PAGE_ROUND_UP(boot.mods[i].end);
                moved = 1;
            }
        uint64_t past = pstore_past(c, bytes);  /* (the ramoops area: past it) */
        if (past) {
            c = past;
            moved = 1;
        }
        if (moved)
            continue;
        if (fits(c, bytes))
            break;
        uint64_t next = ~0ULL;          /* the next RAM region's start past c */
        for (int i = 0; i < boot.nmmap; i++) {
            uint64_t a = PAGE_ROUND_UP(boot.mmap[i].addr);
            if (boot.mmap[i].type == 1 && a > c && a < next)
                next = a;
        }
        if (next == ~0ULL)
            panic("no memory for the page allocator's tables");
        c = next;
    }
    if (ntaken && taken[ntaken - 1].hi == c)
        taken[ntaken - 1].hi = c + bytes;
    else if (ntaken < 8) {
        taken[ntaken].lo = c;
        taken[ntaken++].hi = c + bytes;
    } else
        panic("the page allocator's tables are scattered");
    early_next = c + bytes;
    memset(P2V(c), 0, bytes);
    return P2V(c);
}
#endif

void pmm_init(uint64_t first_free)
{
    lists_init();
    first_free = PAGE_ROUND_UP(first_free);
    uint64_t top = RAM_BASE;            /* the end of RAM */
    for (int i = 0; i < boot.nmmap; i++) {
        uint64_t end = PAGE_ROUND_DOWN(boot.mmap[i].addr + boot.mmap[i].len);
        if (boot.mmap[i].type == 1 && end > top)
            top = end < RAM_BASE + RAM_SIZE ? end : RAM_BASE + RAM_SIZE;
    }
#ifdef ARCH_DIRECT_MAP_GROWS
    early_next = first_free;
    early_reach = arch_direct_map(top); /* (its tables from pmm_early_alloc) */
    if (top > early_reach)
        top = early_reach;
    nframes = (top - RAM_BASE) / PAGE_SIZE;
    refs = pmm_early_alloc(nframes * sizeof *refs);
    pins = pmm_early_alloc(nframes * sizeof *pins);
    if (MEMCG)
        owner = pmm_early_alloc(nframes * sizeof *owner);
    ram = pmm_early_alloc((nframes + 7) / 8);
    nblocks = (nframes + BLOCK_FRAMES - 1) / BLOCK_FRAMES;
    blkfree = pmm_early_alloc(nblocks * sizeof *blkfree);
    pooled = pmm_early_alloc(nblocks);
    pool = pmm_early_alloc(nblocks * sizeof *pool);
#else
    nframes = RAM_SIZE / PAGE_SIZE;
    refs = refs_bss;
    pins = pins_bss;
    owner = owner_bss;
    ram = ram_bss;
    nblocks = (nframes + BLOCK_FRAMES - 1) / BLOCK_FRAMES;
    blkfree = blkfree_bss;
    pooled = pooled_bss;
    pool = pool_bss;
#endif
    /* The free list hands out the last frame given first. Below 4 GiB
       the regions are given first to last, each high to low: the highest
       region goes first and the lowest last, as firmware keeps working
       areas there among its reserved ranges (OVMF's, at 8 MiB: it hangs
       after a restart when a kernel has used them). Memory past 4 GiB is
       given before, so used only after all that: what drivers take at
       boot, for devices that may reach only 4 GiB, stays below. */
    const uint64_t LOW = 0x100000000ULL;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < boot.nmmap; i++) {
            const struct boot_region *e = &boot.mmap[i];
            if (e->type != 1)
                continue;
            uint64_t lo = PAGE_ROUND_UP(e->addr);
            uint64_t hi = PAGE_ROUND_DOWN(e->addr + e->len);
            if (lo < first_free)
                lo = first_free;
            lo = lo > RAM_BASE ? lo : RAM_BASE;
            if (hi > top)
                hi = top;
            if (pass == 0 && lo < LOW)  /* (pass 0: past 4 GiB, pass 1: below) */
                lo = LOW;
            if (pass == 1 && hi > LOW)
                hi = LOW;
            /* the modules stay (wherever the loader put them: under
               PVH, near the top) until pmm_release */
            for (uint64_t pa = hi; pa > lo; pa -= PAGE_SIZE)
                if (!in_module(pa - PAGE_SIZE) && !early_taken(pa - PAGE_SIZE) && !pstore_holds(pa - PAGE_SIZE))
                    give(pa - PAGE_SIZE);
        }
    total_count = free_count;
    if (total_count * PAGE_SIZE >= 64ull << 20)
        kernel_reserve = total_count / 32 < (16ull << 20) / PAGE_SIZE ? total_count / 32 : (16ull << 20) / PAGE_SIZE;
}

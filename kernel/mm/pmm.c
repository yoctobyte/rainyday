/* Nilix: physical frame allocator. A free list threaded through the free
   frames themselves, reached through the direct map. */
#include "../mm.h"
#include "../multiboot.h"
#include "../lib/string.h"

struct free_frame {
    struct free_frame *next;
};

static struct free_frame *free_list;
static uint64_t free_count;
static uint64_t total_count;

/* users of each frame: a frame shared between a file and the programs
   running it (or parent and child) goes back to the free list with its
   last user */
#define NFRAMES (RAM_SIZE / PAGE_SIZE)    /* RAM_BASE..+RAM_SIZE: what the arch has */
static uint16_t refs[NFRAMES];

/* the frames that are RAM this allocator was given; anything else (a
   framebuffer or other device memory mapped into a process) is never
   counted or freed, so every path that drops a mapping is safe for it */
static uint8_t ram[NFRAMES / 8];

static uint64_t fi(uint64_t pa)         /* the frame's index */
{
    return (pa - RAM_BASE) / PAGE_SIZE;
}

static int is_ram(uint64_t pa)
{
    uint64_t i = fi(pa);
    return pa - RAM_BASE < RAM_SIZE && (ram[i / 8] >> (i % 8) & 1);
}

static void give(uint64_t pa)           /* a RAM frame joins the allocator */
{
    uint64_t i = fi(pa);
    ram[i / 8] |= (uint8_t)(1 << (i % 8));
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

void frame_ref(uint64_t pa)
{
    uint16_t *b = bulk_refs(pa);
    if (b)
        (*b)++;
    else if (is_ram(pa))
        refs[fi(pa)]++;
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
    uint16_t *r = &refs[fi(pa)];
    if (*r > 1) {
        (*r)--;
        return;
    }
    *r = 0;
    struct free_frame *f = P2V(pa);
    f->next = free_list;
    free_list = f;
    free_count++;
}

uint64_t frame_alloc(void)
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
    struct free_frame *f = free_list;
    if (!f)
        return 0;
    free_list = f->next;
    free_count--;
    memset(f, 0, PAGE_SIZE);
    refs[fi(V2P(f))] = 1;
    return V2P(f);
}

/* n frames in a row, the first aligned to align bytes (a power of two),
   zeroed, each with one user and freed one by one like any other: memory
   a device reaches by its physical address (hugepages, DMA rings). Rare,
   so a search of all memory and one walk of the free list will do. */
uint64_t frames_alloc_contig(uint64_t n, uint64_t align)
{
    uint64_t step = align > PAGE_SIZE ? align / PAGE_SIZE : 1, nframes = NFRAMES;
    for (uint64_t first = step; first + n <= nframes; first += step) {
        uint64_t i = 0;
        while (i < n && is_ram(RAM_BASE + (first + i) * PAGE_SIZE) && refs[first + i] == 0)
            i++;
        if (i < n) {                    /* (the next start past the one in use) */
            first = (first + i) / step * step;
            continue;
        }
        uint64_t lo = RAM_BASE + first * PAGE_SIZE, hi = lo + n * PAGE_SIZE;
        for (struct free_frame **pp = &free_list; *pp;) {
            uint64_t pa = V2P(*pp);
            if (pa >= lo && pa < hi)
                *pp = (*pp)->next;
            else
                pp = &(*pp)->next;
        }
        free_count -= n;
        for (uint64_t pa = lo; pa < hi; pa += PAGE_SIZE)
            refs[fi(pa)] = 1;
        memset(P2V(lo), 0, n * PAGE_SIZE);
        return lo;
    }
    return 0;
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

void pmm_release(uint64_t lo, uint64_t hi)
{
    lo = PAGE_ROUND_UP(lo);
    hi = PAGE_ROUND_DOWN(hi);
    for (uint64_t pa = hi; pa > lo; pa -= PAGE_SIZE) {
        if (pa - PAGE_SIZE - RAM_BASE >= RAM_SIZE)
            continue;                   /* (not RAM: a module in flash) */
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

void pmm_init(uint64_t first_free)
{
    first_free = PAGE_ROUND_UP(first_free);
    for (int i = 0; i < boot.nmmap; i++) {
        const struct boot_region *e = &boot.mmap[i];
        if (e->type == 1) {
            uint64_t lo = PAGE_ROUND_UP(e->addr);
            uint64_t hi = PAGE_ROUND_DOWN(e->addr + e->len);
            if (lo < first_free)
                lo = first_free;
            lo = lo > RAM_BASE ? lo : RAM_BASE;
            if (hi > RAM_BASE + RAM_SIZE)
                hi = RAM_BASE + RAM_SIZE;
            /* push high to low, so allocation hands out low frames first;
               the modules stay (wherever the loader put them: under PVH,
               near the top) until pmm_release */
            for (uint64_t pa = hi; pa > lo; pa -= PAGE_SIZE)
                if (!in_module(pa - PAGE_SIZE))
                    give(pa - PAGE_SIZE);
        }
    }
    total_count = free_count;
}

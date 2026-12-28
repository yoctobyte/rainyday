/* Rainyday: kernel heap.
 *
 * Every block starts with a 16-byte header recording its size class (or, for
 * a large block, its page count), so kfree needs no size. Classes 32..2048
 * are carved out of whole frames reached through the direct map. Anything
 * larger gets pages of its own from kpages_alloc (mm/vmalloc.c).
 */
#include <stdint.h>
#include "config.h"                     /* (CONFIG_MMU below: without it the cache was off) */
#include "../kmalloc.h"
#include "../mm.h"
#include "../panic.h"
#include "../lib/string.h"
#include "../kprintf.h"

#define HEADER      16
#define MIN_SHIFT   5                   /* 32 bytes */
#define MAX_SHIFT   11                  /* 2048 bytes */
#define NCLASSES    (MAX_SHIFT - MIN_SHIFT + 1)
#define LARGE       0xFFFF

struct header {
    uint32_t cls;                       /* class index, or LARGE */
    uint32_t pages;                     /* LARGE: the pages mapped, header included */
    uint64_t size;                      /* LARGE: bytes asked for */
};

struct free_block {
    struct free_block *next;
};

static struct free_block *free_lists[NCLASSES];
static uint64_t slab_frames, vmalloc_pages, small_live;

/* kmalloc.poison=1 (a test's): a freed block is filled with POISON, and
   checked when it is handed out again. A use after free reads nonsense
   (0x6b6b...: no pointer, no small count) instead of the old values that
   hide it, and a write after free panics at the next kmalloc of its size. */
#define POISON 0x6b
int kmalloc_poison;

/* (its first 8 bytes: who freed it, for the report) */
static void poison_check(const struct header *h, size_t n)
{
    const uint8_t *b = (const uint8_t *)h + HEADER;
    for (size_t i = 8; i < n; i++)
        if (b[i] != POISON) {
            uint64_t by;
            memcpy(&by, b, 8);
            kprintf("kmalloc: a freed block at %p (%lu bytes) written after its kfree "
                    "(byte %lu: %#x); freed from %p\n", (const void *)b, (unsigned long)n,
                    (unsigned long)i, b[i], (void *)(unsigned long)by);
            panic("kmalloc: write after free");
        }
}

static void poison_fill(void *p, size_t n, void *by)
{
    memset(p, POISON, n);
    uint64_t from = (unsigned long)by;          /* (8 bytes on 32 bits too: poison_check reads as many) */
    if (n >= 8)
        memcpy(p, &from, 8);
}

static void *alloc_small(int cls)
{
    if (!free_lists[cls]) {
        uint64_t pa = frame_alloc();
        if (!pa)
            return 0;
        slab_frames++;
        char *page = P2V(pa);
        size_t sz = (size_t)1 << (cls + MIN_SHIFT);
        if (kmalloc_poison)
            memset(page, POISON, PAGE_SIZE);
        for (size_t off = 0; off + sz <= PAGE_SIZE; off += sz) {
            struct free_block *b = (struct free_block *)(page + off);
            b->next = free_lists[cls];
            free_lists[cls] = b;
        }
    }
    struct free_block *b = free_lists[cls];
    free_lists[cls] = b->next;
    small_live++;
    if (kmalloc_poison)
        poison_check((struct header *)b, ((size_t)1 << (cls + MIN_SHIFT)) - HEADER);
    return b;
}

/* large blocks given back, kept mapped for the next of their size (up to
   CACHE_PAGES pages, CACHE_KEEP of each): unmapping costs every CPU a TLB
   flush, and some sizes come and go on every call (recvmsg's buffer).
   (Without an MMU there is no flush to save, and memory is short: none.) */
#ifdef CONFIG_MMU   /* unit-ifdef-ok: two cache sizes, no code */
#define CACHE_PAGES 17                  /* (64 KiB and the header: sendmsg/recvmsg's most) */
#define CACHE_KEEP  64                  /* (of up to 4 pages: datagrams and their bounce buffers, many
                                           alive at once; with 4 kept, a loaded UDP socket's frees each
                                           cost every CPU a flush, with the big lock held: 0164) */
/* (and 16 of the 64 KiB bounce buffers, CACHE_PAGES' own: each thread
   asleep in a recv with a 64 KiB buffer holds one, so with more than 4
   such the frees unmapped again; 1.1 MiB at most) */
/* (and 256 of up to 2 pages: a 4000-byte datagram waiting is one such,
   with its header; four sockets' queues full (RQ_MAX) hold 256) */
#define KEEP_MOST   256
#define KEEP(pages) ((pages) <= 2 ? KEEP_MOST : (pages) <= 4 ? 64 : (pages) == CACHE_PAGES ? 16 : 4)     /* (at most 3 MiB of the
                                           1-2 page ones, 1.8 of 3-4, 1.6 of the rest) */
#else
#define CACHE_PAGES 0
#define CACHE_KEEP  1
#define KEEP_MOST   1
#define KEEP(pages) 1
#endif
static struct header *large_cache[CACHE_PAGES + 1][KEEP_MOST];
static int large_cached[CACHE_PAGES + 1];

/* poisoning on: the blocks free now are filled first */
void kmalloc_poison_on(void)
{
    for (int c = 0; c < NCLASSES; c++)
        for (struct free_block *b = free_lists[c]; b; b = b->next)
            memset((char *)b + HEADER, POISON, ((size_t)1 << (c + MIN_SHIFT)) - HEADER);
    for (int n = 1; n <= CACHE_PAGES; n++)
        for (int i = 0; i < large_cached[n]; i++)
            memset((char *)large_cache[n][i] + HEADER, POISON, (size_t)n * PAGE_SIZE - HEADER);
    kmalloc_poison = 1;
}

static void *alloc_large(size_t total)
{
    uint64_t pages = PAGE_ROUND_UP(total) / PAGE_SIZE;
    if (CACHE_PAGES && pages <= CACHE_PAGES && large_cached[pages]) {
        struct header *h = large_cache[pages][--large_cached[pages]];
        vmalloc_pages += pages;
        if (kmalloc_poison)
            poison_check(h, pages * PAGE_SIZE - HEADER);
        return h;
    }
    struct header *h = kpages_alloc(pages);
    if (!h)
        return 0;
    vmalloc_pages += pages;
    h->pages = (uint32_t)pages;
    return h;
}

uint32_t kmalloc_fail;

/* one in kmalloc_fail, at random (what a caller does without memory is
   seldom seen otherwise; ticket 0015) */
static int fail_now(void)
{
    static uint32_t x = 2463534242u;
    x ^= x << 13, x ^= x >> 17, x ^= x << 5;
    return x % kmalloc_fail == 0;
}

void *kmalloc(uint64_t n)
{
    if (kmalloc_fail && fail_now())     /* (before anything is taken) */
        return 0;
    /* no more than fits: n + HEADER, rounded up to a page, does not wrap,
       and its page count fits the header's 32 bits (audit: no caller was
       found that asks more, but such a size came back as a small block) */
    if (n > (size_t)-1 - 2 * PAGE_SIZE || n / PAGE_SIZE >= (size_t)UINT32_MAX - 1)
        return 0;
    size_t total = (size_t)n + HEADER;
    struct header *h;
    if (total <= ((size_t)1 << MAX_SHIFT)) {
        int cls = 0;
        while (((size_t)1 << (cls + MIN_SHIFT)) < total)
            cls++;
        h = alloc_small(cls);
        if (!h)
            return 0;
        h->cls = (uint32_t)cls;
    } else {
        h = alloc_large(total);
        if (!h)
            return 0;
        h->cls = LARGE;
    }
    h->size = n;
    return (char *)h + HEADER;
}

void *kzalloc(uint64_t n)
{
    void *p = kmalloc(n);
    if (p)
        memset(p, 0, (size_t)n);
    return p;
}

static size_t block_size(struct header *h)
{
    return h->cls == LARGE ? h->size : ((size_t)1 << (h->cls + MIN_SHIFT)) - HEADER;
}

void kfree(void *p)
{
    if (!p)
        return;
    struct header *h = (struct header *)((char *)p - HEADER);
    if (h->cls == LARGE) {
        uint32_t pages = h->pages;
        vmalloc_pages -= pages;
        if (CACHE_PAGES && pages <= CACHE_PAGES && large_cached[pages] < KEEP(pages)) {
            if (kmalloc_poison)
                poison_fill(p, pages * PAGE_SIZE - HEADER, __builtin_return_address(0));
            large_cache[pages][large_cached[pages]++] = h;
            return;
        }
        kpages_free(h, pages);
        return;
    }
    uint32_t cls = h->cls;              /* b->next below overwrites h->cls */
    if (cls >= NCLASSES)
        panic("kfree: corrupt block header");
    if (kmalloc_poison)
        poison_fill(p, ((size_t)1 << (cls + MIN_SHIFT)) - HEADER, __builtin_return_address(0));
    struct free_block *b = (struct free_block *)h;
    b->next = free_lists[cls];
    free_lists[cls] = b;
    small_live--;
}

void kmalloc_stats(struct kmalloc_stats *s)
{
    s->slab_frames = slab_frames;
    s->vmalloc_pages = vmalloc_pages;
    s->vmalloc_used = kpages_span();
    s->small_live = small_live;
}

void *krealloc(void *p, uint64_t n)
{
    if (!p)
        return kmalloc(n);
    struct header *h = (struct header *)((char *)p - HEADER);
    size_t old = block_size(h);
    if (n <= old) {
        if (h->cls == LARGE)
            h->size = n;
        return p;
    }
    void *q = kmalloc(n);
    if (!q)
        return 0;
    memcpy(q, p, h->cls == LARGE ? h->size : old);
    kfree(p);
    return q;
}

char *kstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = kmalloc(n);
    if (d)
        memcpy(d, s, n);
    return d;
}

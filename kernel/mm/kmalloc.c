/* Gibux: kernel heap.
 *
 * Every block starts with a 16-byte header recording its size class (or, for
 * a large block, its page count), so kfree needs no size. Classes 32..2048
 * are carved out of whole frames reached through the direct map. Anything
 * larger comes from the vmalloc area: a range of kernel virtual addresses in
 * its own PML4 slot, mapped page by page. That slot's PDPT exists from boot,
 * so every address space (which copies the kernel half) sees new mappings.
 */
#include <stdint.h>
#include "../kmalloc.h"
#include "../mm.h"
#include "../panic.h"
#include "../lib/string.h"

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
static uint64_t vmalloc_next = VMALLOC_BASE;
static uint64_t slab_frames, vmalloc_pages, small_live;

static void *alloc_small(int cls)
{
    if (!free_lists[cls]) {
        uint64_t pa = frame_alloc();
        if (!pa)
            return 0;
        slab_frames++;
        char *page = P2V(pa);
        size_t sz = (size_t)1 << (cls + MIN_SHIFT);
        for (size_t off = 0; off + sz <= PAGE_SIZE; off += sz) {
            struct free_block *b = (struct free_block *)(page + off);
            b->next = free_lists[cls];
            free_lists[cls] = b;
        }
    }
    struct free_block *b = free_lists[cls];
    free_lists[cls] = b->next;
    small_live++;
    return b;
}

/* ranges of the vmalloc area given back, to be handed out again (each
   with its guard page): the first that is big enough, split */
struct vrange {
    uint64_t va, pages;
    struct vrange *next;
};
static struct vrange *vfree;

static uint64_t va_take(uint64_t pages)
{
    for (struct vrange **r = &vfree; *r; r = &(*r)->next)
        if ((*r)->pages >= pages) {
            struct vrange *f = *r;
            uint64_t va = f->va;
            f->va += pages * PAGE_SIZE;
            f->pages -= pages;
            if (f->pages == 0) {
                *r = f->next;
                kfree(f);
            }
            return va;
        }
    uint64_t va = vmalloc_next;
    if (va + pages * PAGE_SIZE > VMALLOC_BASE + VMALLOC_SIZE)
        return 0;
    vmalloc_next = va + pages * PAGE_SIZE;
    return va;
}

/* back to the free ranges, joined to one that ends where it starts or
   starts where it ends (if no small block is left to note it in, the
   addresses are lost; the pages never are) */
static void va_give(uint64_t va, uint64_t pages)
{
    uint64_t end = va + pages * PAGE_SIZE;
    for (struct vrange *f = vfree; f; f = f->next) {
        if (f->va + f->pages * PAGE_SIZE == va) {
            f->pages += pages;
            return;
        }
        if (end == f->va) {
            f->va = va;
            f->pages += pages;
            return;
        }
    }
    struct vrange *f = kmalloc(sizeof *f);
    if (!f)
        return;
    f->va = va;
    f->pages = pages;
    f->next = vfree;
    vfree = f;
}

static void *alloc_large(size_t total)
{
    uint64_t pages = PAGE_ROUND_UP(total) / PAGE_SIZE;
    uint64_t va = va_take(pages + 1);                       /* a guard page after it */
    if (!va)
        return 0;
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t pa = frame_alloc();
        if (!pa || vm_map(vm_kernel_pml4(), va + i * PAGE_SIZE, pa, PTE_W) < 0) {
            for (uint64_t j = 0; j < i; j++)
                frame_free(vm_unmap(vm_kernel_pml4(), va + j * PAGE_SIZE));
            if (pa)
                frame_free(pa);
            va_give(va, pages + 1);
            return 0;
        }
    }
    vmalloc_pages += pages;
    struct header *h = (struct header *)va;
    h->pages = (uint32_t)pages;
    return h;
}

void *kmalloc(size_t n)
{
    size_t total = n + HEADER;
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

void *kzalloc(size_t n)
{
    void *p = kmalloc(n);
    if (p)
        memset(p, 0, n);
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
        uint64_t va = (uint64_t)h;
        uint32_t pages = h->pages;
        for (uint32_t i = 0; i < pages; i++)
            frame_free(vm_unmap(vm_kernel_pml4(), va + (uint64_t)i * PAGE_SIZE));
        vmalloc_pages -= pages;
        va_give(va, pages + 1);
        return;
    }
    uint32_t cls = h->cls;              /* b->next below overwrites h->cls */
    if (cls >= NCLASSES)
        panic("kfree: corrupt block header");
    struct free_block *b = (struct free_block *)h;
    b->next = free_lists[cls];
    free_lists[cls] = b;
    small_live--;
}

void kmalloc_stats(struct kmalloc_stats *s)
{
    s->slab_frames = slab_frames;
    s->vmalloc_pages = vmalloc_pages;
    s->vmalloc_used = vmalloc_next - VMALLOC_BASE;
    s->small_live = small_live;
}

void *krealloc(void *p, size_t n)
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

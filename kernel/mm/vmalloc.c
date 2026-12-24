/* Rainyday: pages of their own for the kernel's large blocks (kmalloc's),
 * with an MMU: a range of kernel virtual addresses in the vmalloc area (its
 * own PML4 slot), mapped page by page, with an unmapped guard page after
 * each block. That slot's PDPT exists from boot, so every address space
 * (which copies the kernel half) sees new mappings.
 */
#include <stdint.h>
#include "../kmalloc.h"
#include "../mm.h"
#include "vm.h"

static uint64_t vmalloc_next = VMALLOC_BASE;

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

void *kpages_alloc(uint64_t pages)
{
    uint64_t va = va_take(pages + 1);                       /* a guard page after it */
    if (!va)
        return 0;
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t pa = frame_alloc_at(va + i * PAGE_SIZE);
        if (!pa || vm_map(vm_kernel_pml4(), va + i * PAGE_SIZE, pa, PTE_W | PTE_NX) < 0) {
            for (uint64_t j = 0; j < i; j++)
                frame_free(vm_unmap(vm_kernel_pml4(), va + j * PAGE_SIZE));
            if (pa)
                frame_free(pa);
            va_give(va, pages + 1);
            return 0;
        }
    }
    return (void *)(unsigned long)va;
}

/* (ktest=heapnx) a large block's pages may be written, not run: 1; 0: not so */
int kpages_nx(void)
{
    uint8_t *b = kpages_alloc(4);
    int ok = b != 0;
    for (uint64_t i = 0; ok && i < 4; i++) {
        uint64_t e = vm_entry(vm_kernel_pml4(), (uint64_t)(unsigned long)b + i * PAGE_SIZE);
        ok = (e & PTE_P) && (e & PTE_W) && (e & PTE_NX) && !(e & PTE_U);
    }
    if (b)
        kpages_free(b, 4);
    return ok;
}

/* frames someone else holds (a memfd's pages), mapped together here, one
   reference taken on each; kpages_free unmaps them and drops it */
void *kpages_map(const uint64_t *pa, uint64_t pages)
{
    for (uint64_t i = 1; i < pages; i++)
        if (!same_colour(pa[i], pa[0] + i * PAGE_SIZE))
            return 0;                   /* (no address would do for all) */
    uint64_t va = va_take(pages + 1 + colour_mask);
    if (!va)
        return 0;
    if (colour_mask) {                  /* at the first frame's colour; what is too much given back */
        uint64_t skip = ((pa[0] - va) / PAGE_SIZE) & colour_mask, rest = colour_mask - skip;
        if (skip)
            va_give(va, skip);
        va += skip * PAGE_SIZE;
        if (rest)
            va_give(va + (pages + 1) * PAGE_SIZE, rest);
    }
    for (uint64_t i = 0; i < pages; i++) {
        if (vm_map(vm_kernel_pml4(), va + i * PAGE_SIZE, pa[i], PTE_W | PTE_NX) < 0) {
            for (uint64_t j = 0; j < i; j++)
                frame_free(vm_unmap(vm_kernel_pml4(), va + j * PAGE_SIZE));
            va_give(va, pages + 1);
            return 0;
        }
        frame_ref(pa[i]);
    }
    return (void *)(unsigned long)va;
}

void kpages_free(void *p, uint64_t pages)
{
    uint64_t va = (unsigned long)p;
    tlb_defer_begin();                  /* (one shootdown for the block, not one a page) */
    for (uint64_t i = 0; i < pages; i++)
        frame_free_flushed(vm_unmap(vm_kernel_pml4(), va + i * PAGE_SIZE));
    tlb_defer_end();
    va_give(va, pages + 1);             /* (the addresses, once no CPU translates them) */
}

uint64_t kpages_span(void)
{
    return vmalloc_next - VMALLOC_BASE;
}

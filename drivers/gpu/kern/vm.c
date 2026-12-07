/* drivers/gpu/kern: FreeBSD's VM, as much as LinuxKPI's pages need. The
   direct map is the process's own address space at 0: a page's "physical"
   address is its address here (PHYS_TO_DMAP is the identity), so a
   page's memory is reached as FreeBSD's DMAP reaches it, and the address
   is never the bus's: pages come from the gate's DMA memory once the
   device is open (bsd_dma_mem), and busdma asks the host for their bus
   address (kern/busdma.c), refusing anything else.
   Pages: allocated page by page or in runs (an array of struct vm_page
   over one aligned allocation: contig callers step through m[i]), found
   again by address (PHYS_TO_VM_PAGE) through a hash. Fictitious pages
   (device memory) the same, their address the device's.

   Device memory (pmap_mapdev_attr): the host maps the gate's region that
   holds it (hc_mapdev), write-combining if asked; pmap_kextract finds the
   device address back.

   Anonymous objects (shmem files: below). Not here, and a loud stop if
   reached: other VM objects and pagers (LinuxKPI's
   mmap of a cdev and its shmem files: the bridge and our GEM helper do
   those with memfds), user pages (get_user_pages: DRIHOST_USERPTR), vmap
   of pages (kva_alloc fails: callers handle NULL). */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/rwlock.h>
#include <sys/proc.h>
#include <sys/malloc.h>
#include <sys/conf.h>
#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/pmap.h>
#include <vm/vm_page.h>
#include <vm/vm_object.h>
#include <vm/vm_map.h>
#include <vm/vm_pager.h>
#include <vm/vm_extern.h>
#include <vm/vm_phys.h>
#include <vm/vm_radix.h>
#include "../host/hc.h"
#include "kern.h"

#define NOTHERE() panic("%s: not in a driver process", __func__)

struct kva_layout_s kva_layout = { .kva_min = 0, .kva_max = ~(vm_offset_t)0, .dmap_low = 0,
                                   .dmap_high = ~(vm_offset_t)0, .km_low = 0, .km_high = ~(vm_offset_t)0 };
vm_paddr_t dmaplimit = ~(vm_paddr_t)0;
long physmem;
struct vm_object kernel_object_store;
const struct pagerops *pagertab[16];

/* ---- pages by address ---- */

#define NHASH 4096

struct run {
    void *mem;                          /* its memory (0: fictitious) */
    vm_page_t pages;
    u_long n, live;
    int fd;                             /* a memfd's run (an anonymous object's): its descriptor; else -1 */
    unsigned long long bus0;            /* (and its first page's bus address, for the unmap) */
};

struct pent {
    vm_paddr_t pa;
    vm_page_t m;
    struct run *run;
    struct pent *next;
};

static struct pent *hash[NHASH];
static struct mtx plock;                /* (zeroed: usable) */

static u_int hix(vm_paddr_t pa) { return (u_int)((pa >> PAGE_SHIFT) * 2654435761u) % NHASH; }

static void padd(vm_page_t m, struct run *run)
{
    struct pent *e = hc_malloc(sizeof *e);
    if (!e)
        panic("vm: no memory");
    e->pa = m->phys_addr;
    e->m = m;
    e->run = run;
    mtx_lock_spin(&plock);
    e->next = hash[hix(e->pa)];
    hash[hix(e->pa)] = e;
    mtx_unlock_spin(&plock);
}

/* the page's entry taken out; its run, or 0 */
static struct run *pdel(vm_page_t m)
{
    struct run *run = NULL;
    mtx_lock_spin(&plock);
    for (struct pent **pp = &hash[hix(m->phys_addr)]; *pp; pp = &(*pp)->next)
        if ((*pp)->m == m) {
            struct pent *e = *pp;
            *pp = e->next;
            run = e->run;
            hc_free(e);
            break;
        }
    mtx_unlock_spin(&plock);
    return run;
}

static void page_init(vm_page_t m, vm_paddr_t pa, int req)
{
    memset(m, 0, sizeof *m);
    m->phys_addr = pa;
    m->busy_lock = VPB_UNBUSIED;
    m->oflags = VPO_UNMANAGED;
    m->md.pat_mode = VM_MEMATTR_DEFAULT;
    m->ref_count = (req & VM_ALLOC_WIRED) ? 1 : 0;
    m->valid = VM_PAGE_BITS_ALL;
    if (req & VM_ALLOC_ZERO)
        m->flags |= PG_ZERO;
}

static vm_page_t plookup(vm_paddr_t pa)
{
    vm_page_t m = NULL;
    mtx_lock_spin(&plock);
    for (struct pent *e = hash[hix(pa)]; e; e = e->next)
        if (e->pa == pa) {
            m = e->m;
            break;
        }
    mtx_unlock_spin(&plock);
    return m;
}

/* a page by its address. Pages this file made, or else, for ordinary
   memory of the process (a driver's kmalloc'd buffer that it puts in a
   scatterlist: sg_init_one, virt_to_page), a shadow page: Linux has a
   struct page for all memory, and callers go back from it to the address
   (page_to_phys). Shadows are made once per page and kept (there are no
   more than the heap's pages); busdma bounces them to the device (it is
   not DMA memory). */
vm_page_t PHYS_TO_VM_PAGE(vm_paddr_t pa)
{
    vm_page_t m;
    pa = trunc_page(pa);
    if ((m = plookup(pa)) || pa < PAGE_SIZE)
        return m;
    if (!(m = hc_malloc(sizeof *m)))
        return NULL;
    page_init(m, pa, VM_ALLOC_WIRED);
    m->flags |= PG_FICTITIOUS;          /* (nobody's to free) */
    m->oflags |= VPO_UNMANAGED;
    padd(m, NULL);
    return m;
}


/* memory for n pages: the device's DMA memory once it is open (pages are
   what drivers hand the device: TTM's, the GART's), below high, within
   boundary; before that (bsd_init) plain memory, which bus_dma refuses */
void *bsd_dma_mem(size_t len, size_t align, vm_paddr_t high, vm_paddr_t boundary)
{
    if (align < PAGE_SIZE)
        align = PAGE_SIZE;
    if (!hc_dma_ready())
        return hc_aligned(align, len);
    unsigned long long bus;
    void *va = hc_dma_alloc(len, align, boundary, &bus);
    if (va && high && bus + len - 1 > high) {
        hc_dma_free(va, len);           /* (above what the caller's device reaches) */
        return NULL;
    }
    return va;
}

void bsd_dma_mem_free(void *va, size_t len)
{
    if (va && !hc_dma_free(va, len))
        hc_free(va);
}

static vm_page_t run_alloc(int req, u_long n, u_long align, vm_paddr_t high, vm_paddr_t boundary)
{
    struct run *run = hc_malloc(sizeof *run);
    if (!run)
        return NULL;
    run->n = run->live = n;
    run->fd = -1;
    run->bus0 = 0;
    run->mem = bsd_dma_mem(n * PAGE_SIZE, align, high, boundary);
    run->pages = hc_malloc(n * sizeof(struct vm_page));
    if (!run->mem || !run->pages) {
        bsd_dma_mem_free(run->mem, n * PAGE_SIZE);
        hc_free(run->pages);
        hc_free(run);
        if (req & VM_ALLOC_WAITOK)
            panic("vm: no memory for %lu pages", n);
        return NULL;
    }
    if (req & VM_ALLOC_ZERO)
        memset(run->mem, 0, n * PAGE_SIZE);
    for (u_long i = 0; i < n; i++) {
        page_init(&run->pages[i], (vm_paddr_t)(uintptr_t)run->mem + i * PAGE_SIZE, req);
        padd(&run->pages[i], run);
    }
    return run->pages;
}

vm_page_t vm_page_alloc_noobj(int req) { return run_alloc(req, 1, PAGE_SIZE, 0, 0); }
vm_page_t vm_page_alloc_noobj_domain(int domain, int req) { (void)domain; return run_alloc(req, 1, PAGE_SIZE, 0, 0); }

vm_page_t vm_page_alloc_noobj_contig(int req, u_long npages, vm_paddr_t low, vm_paddr_t high, u_long alignment,
                                     vm_paddr_t boundary, vm_memattr_t memattr)
{
    (void)low; (void)memattr;
    return run_alloc(req, npages, alignment, high, boundary);
}

vm_page_t vm_page_alloc_noobj_contig_domain(int domain, int req, u_long npages, vm_paddr_t low, vm_paddr_t high,
                                            u_long alignment, vm_paddr_t boundary, vm_memattr_t memattr)
{
    (void)domain;
    return vm_page_alloc_noobj_contig(req, npages, low, high, alignment, boundary, memattr);
}

void vm_page_free(vm_page_t m)
{
    if (m->flags & PG_FICTITIOUS)
        return;                         /* (vm_phys_fictitious_unreg_range's) */
    struct run *run = pdel(m);
    if (!run)
        panic("vm_page_free: %p is not a page", (void *)m);
    if (--run->live == 0) {
        if (run->fd >= 0) {
            hc_dma_unmap_user(run->mem, run->n * PAGE_SIZE, run->bus0);
            hc_memfd_free(run->fd, run->mem, run->n * PAGE_SIZE);
        } else
            bsd_dma_mem_free(run->mem, run->n * PAGE_SIZE);
        hc_free(run->pages);
        hc_free(run);
    }
}

bool vm_page_unwire_noq(vm_page_t m)
{
    u_int old = atomic_fetchadd_int(&m->ref_count, -1);
    if (VPRC_WIRE_COUNT(old) == 0)
        panic("vm_page_unwire_noq: %p not wired", (void *)m);
    return VPRC_WIRE_COUNT(old) == 1;
}

void vm_page_unwire(vm_page_t m, uint8_t queue)
{
    (void)queue;
    if (vm_page_unwire_noq(m) && !m->object)
        vm_page_free(m);
}

int vm_page_reclaim_contig(int req, u_long npages, vm_paddr_t low, vm_paddr_t high, u_long alignment,
                           vm_paddr_t boundary)
{
    (void)req; (void)npages; (void)low; (void)high; (void)alignment; (void)boundary;
    return ENOMEM;
}

u_int vm_free_count(void) { return 1u << 20; }
void vm_wait(vm_object_t obj) { (void)obj; hc_yield(); }

/* ---- fictitious pages: device memory ---- */

void vm_page_initfake(vm_page_t m, vm_paddr_t paddr, vm_memattr_t memattr)
{
    page_init(m, paddr, VM_ALLOC_WIRED);
    m->flags = PG_FICTITIOUS;
    m->md.pat_mode = memattr;
}

vm_page_t vm_page_getfake(vm_paddr_t paddr, vm_memattr_t memattr)
{
    vm_page_t m = hc_malloc(sizeof *m);
    if (!m)
        panic("vm: no memory");
    vm_page_initfake(m, paddr, memattr);
    return m;
}

void vm_page_updatefake(vm_page_t m, vm_paddr_t paddr, vm_memattr_t memattr)
{
    m->phys_addr = paddr;
    m->md.pat_mode = memattr;
}

int vm_phys_fictitious_reg_range(vm_paddr_t start, vm_paddr_t end, vm_memattr_t memattr)
{
    u_long n = (end - start) / PAGE_SIZE;
    struct run *run = hc_malloc(sizeof *run);
    vm_page_t pages = hc_malloc(n * sizeof(struct vm_page));
    if (!run || !pages) {
        hc_free(run);
        hc_free(pages);
        return ENOMEM;
    }
    run->mem = NULL;
    run->pages = pages;
    run->n = run->live = n;
    run->fd = -1;
    run->bus0 = 0;
    for (u_long i = 0; i < n; i++) {
        vm_page_initfake(&pages[i], start + i * PAGE_SIZE, memattr);
        padd(&pages[i], run);
    }
    return 0;
}

void vm_phys_fictitious_unreg_range(vm_paddr_t start, vm_paddr_t end)
{
    struct run *run = NULL;
    for (vm_paddr_t pa = start; pa < end; pa += PAGE_SIZE) {
        vm_page_t m = plookup(trunc_page(pa));
        if (m)
            run = pdel(m);
    }
    if (run) {
        hc_free(run->pages);
        hc_free(run);
    }
}

/* ---- pmap ---- */

struct devmap {
    void *va;
    vm_paddr_t pa;
    vm_size_t size;
    struct devmap *next;
};
static struct devmap *devmaps;

void *pmap_mapdev_attr(vm_paddr_t pa, vm_size_t size, int mode)
{
    vm_paddr_t base = trunc_page(pa);
    vm_size_t len = round_page(pa + size) - base;
    char *va = hc_mapdev(base, len, mode == VM_MEMATTR_WRITE_COMBINING);
    if (!va)
        return NULL;
    struct devmap *d = hc_malloc(sizeof *d);
    if (!d)
        panic("vm: no memory");
    d->va = va;
    d->pa = base;
    d->size = len;
    mtx_lock_spin(&plock);
    d->next = devmaps;
    devmaps = d;
    mtx_unlock_spin(&plock);
    return va + (pa - base);
}

void *pmap_mapdev(vm_paddr_t pa, vm_size_t size) { return pmap_mapdev_attr(pa, size, VM_MEMATTR_UNCACHEABLE); }

void pmap_unmapdev(void *va, vm_size_t size)
{
    (void)size;
    struct devmap *d = NULL;
    mtx_lock_spin(&plock);
    for (struct devmap **pp = &devmaps; *pp; pp = &(*pp)->next)
        if ((char *)va >= (char *)(*pp)->va && (char *)va < (char *)(*pp)->va + (*pp)->size) {
            d = *pp;
            *pp = d->next;
            break;
        }
    mtx_unlock_spin(&plock);
    if (!d) {
        size_t len;
        if (va == hc_pci_rom(&len))
            return;                     /* (pmap_mapbios's: the host's ROM copy, pmap_unmapbios is this) */
        panic("pmap_unmapdev: %p not mapped", va);
    }
    hc_unmapdev(d->va, d->size);
    hc_free(d);
}

vm_paddr_t pmap_kextract(vm_offset_t va)
{
    vm_paddr_t pa = va;
    mtx_lock_spin(&plock);
    for (struct devmap *d = devmaps; d; d = d->next)
        if (va >= (vm_offset_t)d->va && va < (vm_offset_t)d->va + d->size) {
            pa = d->pa + (va - (vm_offset_t)d->va);
            break;
        }
    mtx_unlock_spin(&plock);
    return pa;
}

void pmap_page_set_memattr(vm_page_t m, vm_memattr_t ma) { m->md.pat_mode = ma; }
bool pmap_page_is_mapped(vm_page_t m) { (void)m; return false; }
void pmap_invalidate_cache(void) {}
void pmap_remove_all(vm_page_t m) { (void)m; }

/* vmap: no remapping of a process's memory (callers take NULL) */
void pmap_zero_page(vm_page_t m) { memset((void *)PHYS_TO_DMAP(VM_PAGE_TO_PHYS(m)), 0, PAGE_SIZE); }
void pmap_copy_page(vm_page_t src, vm_page_t dst)
{
    memcpy((void *)PHYS_TO_DMAP(VM_PAGE_TO_PHYS(dst)), (void *)PHYS_TO_DMAP(VM_PAGE_TO_PHYS(src)), PAGE_SIZE);
}
/* a mapping's caching: a process cannot change its own pages' (they stay
   write-back; x86 DMA snoops, so the device still sees what was written) */
int pmap_change_attr(void *va, vm_size_t size, int mode) { (void)va; (void)size; (void)mode; return 0; }
void vm_page_reference(vm_page_t m) { (void)m; }

/* Linux's vmap: the pages as one range. Pages here are already mapped,
   each where it is (the DMA memory's huge pages cannot be mapped again a
   page at a time), so this works when they are one run, in order, as
   TTM's pool allocates them (in large orders); otherwise NULL, said
   aloud (the caller fails cleanly: radeon then runs without that buffer
   object's CPU mapping). vunmap: nothing to undo. */
void *vmap(vm_page_t *pages, unsigned int count, unsigned long flags, int prot)   /* (struct page is vm_page in LinuxKPI) */
{
    (void)flags; (void)prot;
    if (!count)
        return NULL;
    char *base = (char *)PHYS_TO_DMAP(VM_PAGE_TO_PHYS(pages[0]));
    for (unsigned int i = 1; i < count; i++)
        if ((char *)PHYS_TO_DMAP(VM_PAGE_TO_PHYS(pages[i])) != base + (size_t)i * PAGE_SIZE) {
            printf("vmap: %u pages not one run (page %u elsewhere): not mapped\n", count, i);
            return NULL;
        }
    return base;
}

void vunmap(void *addr) { (void)addr; }

void *kva_alloc(vm_size_t size) { (void)size; return NULL; }
void kva_free(void *addr, vm_size_t size) { (void)addr; (void)size; }
void pmap_qenter(void *va, vm_page_t *m, int count) { (void)va; (void)m; (void)count; NOTHERE(); }
void pmap_qremove(void *va, int count) { (void)va; (void)count; NOTHERE(); }

/* ---- user memory and VM objects: not here ---- */

vm_paddr_t pmap_extract(pmap_t pmap, vm_offset_t va) { (void)pmap; (void)va; return 0; }
vm_page_t pmap_extract_and_hold(pmap_t pmap, vm_offset_t va, vm_prot_t prot) { (void)pmap; (void)va; (void)prot; return NULL; }
int vm_fault_quick_hold_pages(vm_map_t map, vm_offset_t addr, vm_size_t len, vm_prot_t prot, vm_page_t *ma, int max_count)
{
    (void)map; (void)addr; (void)len; (void)prot; (void)ma; (void)max_count;
    return -1;
}
bool vm_map_range_valid_KBI(vm_map_t map, vm_offset_t start, vm_offset_t end)
{
    (void)map; (void)start; (void)end;
    return false;
}
int vm_fault_disable_pagefaults(void) { return 0; }
void vm_fault_enable_pagefaults(int save) { (void)save; }
int vslock(void *addr, size_t len) { (void)addr; (void)len; return EFAULT; }
void vsunlock(void *addr, size_t len) { (void)addr; (void)len; }

int vm_map_remove(vm_map_t map, vm_offset_t start, vm_offset_t end) { (void)map; (void)start; (void)end; NOTHERE(); }
int vm_mmap_object(vm_map_t map, vm_offset_t *addr, vm_size_t size, vm_prot_t prot, vm_prot_t maxprot, int flags,
                   vm_object_t object, vm_ooffset_t foff, boolean_t writecounted, struct thread *td)
{
    (void)map; (void)addr; (void)size; (void)prot; (void)maxprot; (void)flags; (void)object; (void)foff;
    (void)writecounted; (void)td;
    NOTHERE();
}
bool vm_page_busy_acquire(vm_page_t m, int allocflags) { (void)m; (void)allocflags; return true; }
void vm_page_xunbusy_hard(vm_page_t m) { (void)m; }
void vm_page_dirty_KBI(vm_page_t m) { m->dirty = VM_PAGE_BITS_ALL; }
void vm_page_valid(vm_page_t m) { m->valid = VM_PAGE_BITS_ALL; }

/* a run of n pages on a memfd of their own, mapped for the device in one
   run of bus addresses (with an IOMMU); NULL if not to be had (no IOMMU:
   the pages are not one run of bus addresses; or no descriptors left) */
static vm_page_t run_memfd(u_long n)
{
    size_t len = n * PAGE_SIZE;
    void *va = NULL;
    unsigned long long *bus = hc_malloc(n * sizeof *bus);
    int fd = bus ? hc_memfd(len, &va) : -1;
    if (fd < 0) {
        hc_free(bus);
        return NULL;
    }
    if (hc_dma_map_user(va, len, bus) < 0 || hc_dma_bus(va, len) != bus[0]) {
        if (bus[0] && hc_dma_bus(va, PAGE_SIZE) == bus[0])
            hc_dma_unmap_user(va, len, bus[0]);
        hc_memfd_free(fd, va, len);
        hc_free(bus);
        return NULL;
    }
    struct run *run = hc_malloc(sizeof *run);
    vm_page_t pages = run ? hc_malloc(n * sizeof(struct vm_page)) : NULL;
    if (!pages) {
        hc_free(run);
        hc_dma_unmap_user(va, len, bus[0]);
        hc_memfd_free(fd, va, len);
        hc_free(bus);
        return NULL;
    }
    run->n = run->live = n;
    run->mem = va;
    run->pages = pages;
    run->fd = fd;
    run->bus0 = bus[0];
    hc_free(bus);
    for (u_long i = 0; i < n; i++) {    /* (a memfd's pages are zero) */
        page_init(&pages[i], (vm_paddr_t)(uintptr_t)va + i * PAGE_SIZE, 0);
        padd(&pages[i], run);
    }
    return pages;
}

/* ---- anonymous objects: LinuxKPI's shmem files (i915's GEM objects) ----

   vm_pager_allocate(OBJT_SWAP or OBJT_DEFAULT, no handle): an object of
   the size asked, its pages zeroed, from the gate's DMA memory as every
   page here (so bus_dma finds their bus addresses), kept in an array by
   index. Made as one run when the object is made: i915 maps whole objects
   (contexts, rings: i915_gem_object_pin_map's vmap), and vmap here works
   on one run only; if no run that large is to be had, each page at its
   first vm_page_grab_valid instead (said once: vmaps of it will fail).
   The run is a memfd of the object's own when it can be (with an IOMMU:
   one run of bus addresses), so a client maps the object itself and
   nothing beside it (bsd_anon_memfd, the bridge's mmap); else the gate's
   DMA memory, which no client maps. Nothing is paged out:
   no swap, no pageout daemon; a page goes at vm_object_page_remove
   (shmem's truncate: i915 purging an object it was told it may drop) or
   with the object (its last vm_object_deallocate). A page still wired
   then (a driver holding it) leaves the object and is freed at its last
   unwire (vm_page_unwire: a page with no object is freed). Another
   process's view of an object (a client's mmap of a GEM object: i915's
   mmap_offset fault path, vm_page_grab_iter) is not here yet. */

struct anon {
    struct vm_object o;                 /* (first: the object is the anon) */
    vm_page_t *pages;                   /* by index; NULL: not made yet */
};

static struct anon *anon_of(vm_object_t obj)
{
    if (!obj || (obj->type != OBJT_SWAP && obj->type != OBJT_DEFAULT))
        panic("vm: object %p is not an anonymous one", (void *)obj);
    return (struct anon *)obj;
}

vm_object_t vm_pager_allocate(objtype_t type, void *handle, vm_ooffset_t size, vm_prot_t prot, vm_ooffset_t off,
                              struct ucred *cred)
{
    (void)prot; (void)cred;
    if ((type != OBJT_SWAP && type != OBJT_DEFAULT) || handle || off)
        panic("vm_pager_allocate: type %d with a handle or an offset: not here", (int)type);
    vm_pindex_t n = OFF_TO_IDX(round_page(size));
    struct anon *a = hc_malloc(sizeof *a);
    if (!a)
        return NULL;
    memset(a, 0, sizeof *a);
    a->pages = n ? hc_malloc(n * sizeof(vm_page_t)) : NULL;
    if (n && !a->pages) {
        hc_free(a);
        return NULL;
    }
    if (n)
        memset(a->pages, 0, n * sizeof(vm_page_t));
    vm_page_t run = n ? run_memfd(n) : NULL;
    if (n && !run)
        run = run_alloc(VM_ALLOC_ZERO, n, PAGE_SIZE, 0, 0);
    if (n && !run)
        printf("vm: an anonymous object of %lu pages not made as one run: each page by itself\n", (u_long)n);
    for (vm_pindex_t i = 0; run && i < n; i++) {
        run[i].object = &a->o;
        run[i].pindex = i;
        run[i].oflags &= ~VPO_UNMANAGED;  /* (managed: LinuxKPI's put_page unwires it, the object keeps it) */
        a->pages[i] = &run[i];
    }
    a->o.resident_page_count = run ? (int)n : 0;
    rw_init(&a->o.lock, "anon object");
    a->o.type = type;
    a->o.size = n;
    a->o.ref_count = 1;
    a->o.memattr = VM_MEMATTR_DEFAULT;
    return &a->o;
}

int vm_page_grab_valid(vm_page_t *mp, vm_object_t object, vm_pindex_t pindex, int allocflags)
{
    struct anon *a = anon_of(object);
    *mp = NULL;
    if (pindex >= object->size)
        return VM_PAGER_FAIL;
    vm_page_t m = a->pages[pindex];
    if (!m) {
        m = run_alloc(VM_ALLOC_ZERO | (allocflags & VM_ALLOC_WAITOK), 1, PAGE_SIZE, 0, 0);
        if (!m)
            return VM_PAGER_FAIL;
        m->object = object;
        m->pindex = pindex;
        m->oflags &= ~VPO_UNMANAGED;
        m->md.pat_mode = object->memattr;
        a->pages[pindex] = m;
        object->resident_page_count++;
    }
    if (allocflags & VM_ALLOC_WIRED)
        atomic_add_int(&m->ref_count, 1);
    *mp = m;
    return VM_PAGER_OK;
}

/* a page leaves its object: freed now, or (wired) at its last unwire */
static void anon_drop(struct anon *a, vm_pindex_t i)
{
    vm_page_t m = a->pages[i];
    a->pages[i] = NULL;
    a->o.resident_page_count--;
    m->object = NULL;
    if (VPRC_WIRE_COUNT(m->ref_count) == 0)
        vm_page_free(m);
}

void vm_object_page_remove(vm_object_t object, vm_pindex_t start, vm_pindex_t end, int options)
{
    struct anon *a = anon_of(object);
    if (end == 0 || end > object->size)
        end = object->size;
    for (vm_pindex_t i = start; i < end; i++) {
        vm_page_t m = a->pages[i];
        if (!m)
            continue;
        if (VPRC_WIRE_COUNT(m->ref_count) && (options & OBJPR_CLEANONLY))
            continue;                   /* (in use: kept, as FreeBSD keeps wired pages) */
        anon_drop(a, i);
    }
}

void vm_object_reference(vm_object_t object)
{
    if (object)
        atomic_add_int(&object->ref_count, 1);
}

void vm_object_deallocate(vm_object_t object)
{
    if (!object || atomic_fetchadd_int(&object->ref_count, -1) != 1)
        return;
    struct anon *a = anon_of(object);
    for (vm_pindex_t i = 0; i < object->size; i++)
        if (a->pages[i])
            anon_drop(a, i);
    rw_destroy(&object->lock);
    hc_free(a->pages);
    hc_free(a);
}

/* an anonymous object's memfd, for a client's mmap: 0, *fd and *len (the
   object whole); -1 if its memory is not one (the gate's DMA memory) */
int bsd_anon_memfd(vm_object_t object, int *fd, size_t *len)
{
    struct anon *a = anon_of(object);
    if (!object->size || !a->pages[0])
        return -1;
    long long off;
    size_t n = (size_t)object->size * PAGE_SIZE;
    void *va = (void *)PHYS_TO_DMAP(VM_PAGE_TO_PHYS(a->pages[0]));
    if (hc_memfd_where(va, n, fd, &off) < 0 || off)
        return -1;
    *len = n;
    return 0;
}

int vm_object_set_memattr(vm_object_t object, vm_memattr_t memattr)
{
    object->memattr = memattr;
    return KERN_SUCCESS;
}

/* i915's legacy GEM_MMAP (drm-kmod's: the object mapped straight into
   the caller's vm_map): never here, the caller being another process.
   proc0's address space is empty with no room (lim_cur_proc 0), so it
   fails ENOMEM before these */
struct vmspace vmspace0;
rlim_t lim_cur_proc(struct proc *p, int which) { (void)p; (void)which; return 0; }
int vm_map_find(vm_map_t map, vm_object_t object, vm_ooffset_t offset, vm_offset_t *addr, vm_size_t length,
                vm_offset_t max_addr, int find_space, vm_prot_t prot, vm_prot_t max, int cow)
{
    (void)map; (void)object; (void)offset; (void)addr; (void)length; (void)max_addr; (void)find_space;
    (void)prot; (void)max; (void)cow;
    NOTHERE();
}
int vm_mmap_to_errno(int rv) { (void)rv; return ENOMEM; }

/* the shrinker's questions: no pageout daemon, no swap */
struct proc *pageproc;
void swap_pager_status(int *total, int *used) { *total = 0, *used = 0; }

/* i915 before Sandy Bridge (gen < 6): its GTT is the chipset's (FreeBSD's
   agp_i810, the GMCH's), not here */
void *intel_gtt_get(void) { NOTHERE(); }
void intel_gtt_install_pte(unsigned int index, vm_paddr_t addr, unsigned int flags)
{
    (void)index; (void)addr; (void)flags;
    NOTHERE();
}
uint32_t intel_gtt_read_pte(unsigned int entry) { (void)entry; NOTHERE(); }
void intel_gtt_clear_range(unsigned int first, unsigned int n) { (void)first; (void)n; NOTHERE(); }
int intel_gtt_chipset_flush(void) { NOTHERE(); }
/* i915's stolen memory (FreeBSD's early PCI quirks find it): none yet (the
   gate gives a process the card's BARs, not RAM the BIOS kept for it) */
vm_paddr_t intel_graphics_stolen_base, intel_graphics_stolen_size;

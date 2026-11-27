/* drivers/gpu/kern: bus_dma, x86's interface (machine/bus_dma.h calls
   through the tag's impl). The device reaches only the gate's DMA memory
   (host/pci.c): a mapping is that memory's bus address, found by the
   host (hc_dma_bus), checked against the tag (below lowaddr, alignment,
   boundary, one segment's size). Other memory (a driver's kmalloc'd
   command buffer: virtio-gpu's) is bounced, as Linux's swiotlb does: the
   device gets a copy in the gate's DMA memory, filled at the load and each
   PREWRITE sync, copied back at each POSTREAD, freed at the unload; a load
   without a map to keep the bounce in is refused (EINVAL). Either way the
   device is never handed an address outside the gate's memory: without an
   IOMMU a wrong address is a write to someone else's RAM. Nothing is
   identity-mapped (a page's "physical" address here is its process
   address, not the bus's). x86 DMA is cache-coherent: sync is a fence.

   Used by LinuxKPI's DMA API (linux_pci.c: dma_map_*, dma_alloc_coherent,
   the scatterlist maps) and through it by TTM and the drivers. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/bus.h>
#include <vm/vm.h>
#include <vm/pmap.h>
#include <machine/bus.h>
#include <x86/include/busdma_impl.h>
#include "../host/hc.h"
#include "kern.h"

struct bus_dmamap {
    int loaded;
    void *orig, *bounce;                /* a bounced load: the driver's memory, its copy */
    size_t len;
};

static struct bus_dma_impl rd_impl;

static int tag_create(bus_dma_tag_t parent, bus_size_t alignment, bus_addr_t boundary, bus_addr_t lowaddr,
                      bus_addr_t highaddr, bus_size_t maxsize, int nsegments, bus_size_t maxsegsz, int flags,
                      bus_dma_lock_t *lockfunc, void *lockfuncarg, bus_dma_tag_t *dmat)
{
    struct bus_dma_tag_common *t = hc_malloc(sizeof *t), *p = (struct bus_dma_tag_common *)parent;
    if (!t)
        return ENOMEM;
    if (!alignment)
        alignment = 1;
    *t = (struct bus_dma_tag_common){ .impl = &rd_impl, .alignment = alignment, .boundary = boundary,
                                      .lowaddr = lowaddr, .highaddr = highaddr, .maxsize = maxsize,
                                      .nsegments = (u_int)nsegments, .maxsegsz = maxsegsz, .flags = flags,
                                      .lockfunc = lockfunc, .lockfuncarg = lockfuncarg };
    if (p) {                            /* a child is no less constrained than its parent */
        t->lowaddr = MIN(t->lowaddr, p->lowaddr);
        t->highaddr = MAX(t->highaddr, p->highaddr);
        t->alignment = MAX(t->alignment, p->alignment);
        if (p->boundary && (!t->boundary || p->boundary < t->boundary))
            t->boundary = p->boundary;
    }
    *dmat = (bus_dma_tag_t)t;
    return 0;
}

int bus_dma_tag_create(bus_dma_tag_t parent, bus_size_t alignment, bus_addr_t boundary, bus_addr_t lowaddr,
                       bus_addr_t highaddr, bus_dma_filter_t *filtfunc, void *filtfuncarg, bus_size_t maxsize,
                       int nsegments, bus_size_t maxsegsz, int flags, bus_dma_lock_t *lockfunc, void *lockfuncarg,
                       bus_dma_tag_t *dmat)
{
    if (filtfunc)
        return EINVAL;                  /* (FreeBSD's no longer takes filters either) */
    (void)filtfuncarg;
    return tag_create(parent, alignment, boundary, lowaddr, highaddr, maxsize, nsegments, maxsegsz, flags,
                      lockfunc, lockfuncarg, dmat);
}

static int tag_destroy(bus_dma_tag_t dmat)
{
    hc_free(dmat);
    return 0;
}

int bus_dma_tag_destroy(bus_dma_tag_t dmat) { return tag_destroy(dmat); }

static bool id_mapped(bus_dma_tag_t dmat, vm_paddr_t buf, bus_size_t buflen)
{
    (void)dmat; (void)buf; (void)buflen;
    return false;                       /* (never: addresses here are not the bus's) */
}

static int map_create(bus_dma_tag_t dmat, int flags, bus_dmamap_t *mapp)
{
    (void)dmat; (void)flags;
    *mapp = hc_malloc(sizeof **mapp);
    if (!*mapp)
        return ENOMEM;
    **mapp = (struct bus_dmamap){ 0 };
    return 0;
}

static int map_destroy(bus_dma_tag_t dmat, bus_dmamap_t map)
{
    (void)dmat;
    if (map && map->loaded)
        return EBUSY;
    hc_free(map);
    return 0;
}

/* buf: an address here ("physical" = the process's, the direct map at 0) */
static int load_phys(bus_dma_tag_t dmat, bus_dmamap_t map, vm_paddr_t buf, bus_size_t buflen, int flags,
                     bus_dma_segment_t *segs, int *segp)
{
    struct bus_dma_tag_common *t = (struct bus_dma_tag_common *)dmat;
    (void)flags;
    unsigned long long bus = hc_dma_bus((const void *)(uintptr_t)buf, buflen);
    void *bounce = NULL;
    if (!bus) {                         /* bounced (above), within the tag's limits */
        if (!map || map->bounce || !buflen) {
            printf("bus_dma: %#jx+%#jx is not the device's DMA memory: refused\n", (uintmax_t)buf, (uintmax_t)buflen);
            return EINVAL;
        }
        bounce = hc_dma_alloc(buflen, MAX(t->alignment, 64), t->boundary, &bus);
        if (!bounce)
            return ENOMEM;
    }
    if (bus + buflen - 1 > t->lowaddr || (t->alignment > 1 && (bus & (t->alignment - 1))) ||
        (t->boundary && bus / t->boundary != (bus + buflen - 1) / t->boundary) ||
        (t->maxsegsz && buflen > t->maxsegsz) || *segp + 1 >= (int)MAX(t->nsegments, 1u)) {
        printf("bus_dma: %#llx+%#jx outside the tag's limits (low %#jx, align %#jx, boundary %#jx): refused\n",
               bus, (uintmax_t)buflen, (uintmax_t)t->lowaddr, (uintmax_t)t->alignment, (uintmax_t)t->boundary);
        if (bounce)
            hc_dma_free(bounce, buflen);
        return EFBIG;
    }
    if (bounce) {
        memcpy(bounce, (const void *)(uintptr_t)buf, buflen);
        map->orig = (void *)(uintptr_t)buf;
        map->bounce = bounce;
        map->len = buflen;
    }
    ++*segp;
    segs[*segp].ds_addr = bus;
    segs[*segp].ds_len = buflen;
    if (map)
        map->loaded = 1;
    return 0;
}

static int load_ma(bus_dma_tag_t dmat, bus_dmamap_t map, struct vm_page **ma, bus_size_t tlen, int ma_offs,
                   int flags, bus_dma_segment_t *segs, int *segp)
{
    (void)dmat; (void)map; (void)ma; (void)tlen; (void)ma_offs; (void)flags; (void)segs; (void)segp;
    return EOPNOTSUPP;
}

static int load_buffer(bus_dma_tag_t dmat, bus_dmamap_t map, void *buf, bus_size_t buflen, struct pmap *pmap,
                       int flags, bus_dma_segment_t *segs, int *segp)
{
    (void)pmap;
    return load_phys(dmat, map, (vm_paddr_t)(uintptr_t)buf, buflen, flags, segs, segp);
}

static void map_unload(bus_dma_tag_t dmat, bus_dmamap_t map)
{
    (void)dmat;
    if (map) {
        if (map->bounce)
            hc_dma_free(map->bounce, map->len);
        map->bounce = map->orig = NULL;
        map->loaded = 0;
    }
}

static void map_sync(bus_dma_tag_t dmat, bus_dmamap_t map, bus_dmasync_op_t op)
{
    (void)dmat;
    if (map && map->bounce && (op & BUS_DMASYNC_PREWRITE))
        memcpy(map->bounce, map->orig, map->len);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (map && map->bounce && (op & BUS_DMASYNC_POSTREAD))
        memcpy(map->orig, map->bounce, map->len);
}

static int mem_alloc(bus_dma_tag_t dmat, void **vaddr, int flags, bus_dmamap_t *mapp)
{
    struct bus_dma_tag_common *t = (struct bus_dma_tag_common *)dmat;
    *vaddr = bsd_dma_mem(t->maxsize, t->alignment, t->lowaddr, t->boundary);
    if (!*vaddr)
        return ENOMEM;
    if (flags & BUS_DMA_ZERO)
        memset(*vaddr, 0, t->maxsize);
    *mapp = NULL;
    return 0;
}

static void mem_free(bus_dma_tag_t dmat, void *vaddr, bus_dmamap_t map)
{
    (void)map;
    bsd_dma_mem_free(vaddr, ((struct bus_dma_tag_common *)dmat)->maxsize);
}

static bus_dma_segment_t *map_complete(bus_dma_tag_t dmat, bus_dmamap_t map, bus_dma_segment_t *segs, int nsegs,
                                       int error)
{
    (void)dmat; (void)map; (void)nsegs; (void)error;
    return segs;
}

static struct bus_dma_impl rd_impl = {
    .tag_create = tag_create,
    .tag_destroy = tag_destroy,
    .id_mapped = id_mapped,
    .map_create = map_create,
    .map_destroy = map_destroy,
    .mem_alloc = mem_alloc,
    .mem_free = mem_free,
    .load_ma = load_ma,
    .load_phys = load_phys,
    .load_buffer = load_buffer,
    .map_complete = map_complete,
    .map_unload = map_unload,
    .map_sync = map_sync,
};

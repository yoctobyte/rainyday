/* drivers/gpu/kern: bus_dma tags. A tag is its constraints only, for now:
   no DMA mapping yet (that is the device gate's IOMMU: VFIO_IOMMU_MAP_DMA,
   to come with the first driver that does DMA; bochs does none). */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/bus.h>
#include <machine/bus.h>
#include "../host/hc.h"
#include "kern.h"

struct bsd_dmatag {
    bus_size_t alignment, maxsize, maxsegsz;
    bus_addr_t boundary, lowaddr, highaddr;
    int nsegments, flags;
};

int bus_dma_tag_create(bus_dma_tag_t parent, bus_size_t alignment, bus_addr_t boundary, bus_addr_t lowaddr,
                       bus_addr_t highaddr, bus_dma_filter_t *filtfunc, void *filtfuncarg, bus_size_t maxsize,
                       int nsegments, bus_size_t maxsegsz, int flags, bus_dma_lock_t *lockfunc, void *lockfuncarg,
                       bus_dma_tag_t *dmat)
{
    (void)parent; (void)filtfunc; (void)filtfuncarg; (void)lockfunc; (void)lockfuncarg;
    struct bsd_dmatag *t = hc_malloc(sizeof *t);
    if (!t)
        return ENOMEM;
    *t = (struct bsd_dmatag){ alignment, maxsize, maxsegsz, boundary, lowaddr, highaddr, nsegments, flags };
    *dmat = (bus_dma_tag_t)t;
    return 0;
}

int bus_dma_tag_destroy(bus_dma_tag_t dmat)
{
    hc_free(dmat);
    return 0;
}

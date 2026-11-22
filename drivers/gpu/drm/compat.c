/* drivers/gpu/drm: what Linux exports and drm-kmod keeps static or lacks */
#include <linux/kernel.h>
#include <linux/dma-buf.h>

int dma_buf_begin_cpu_access(struct dma_buf *dmabuf, enum dma_data_direction dir)
{
    if (!dmabuf)
        return -EINVAL;
    return dmabuf->ops->begin_cpu_access ? dmabuf->ops->begin_cpu_access(dmabuf, dir) : 0;
}

int dma_buf_end_cpu_access(struct dma_buf *dmabuf, enum dma_data_direction dir)
{
    if (!dmabuf)
        return -EINVAL;
    return dmabuf->ops->end_cpu_access ? dmabuf->ops->end_cpu_access(dmabuf, dir) : 0;
}

/* devm_ioremap (linux/io.h, ours): ioremap, undone (iounmap) when the
   device's resources go, as LinuxKPI's devm_memremap does for WC */
#include <linux/io.h>
#include <linux/device.h>

static void devm_iounmap_release(struct device *dev, void *p)
{
    (void)dev;
    iounmap(*(void **)p);
}

void *rainyday_devm_ioremap(struct device *dev, resource_size_t offset, resource_size_t size)
{
    void **dr = devres_alloc(devm_iounmap_release, sizeof *dr, GFP_KERNEL);
    if (!dr)
        return NULL;
    void *addr = ioremap(offset, size);
    if (!addr) {
        devres_free(dr);
        return NULL;
    }
    *dr = addr;
    devres_add(dev, dr);
    return addr;
}

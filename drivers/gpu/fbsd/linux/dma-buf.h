/* drivers/gpu/fbsd: drm-kmod's, and the CPU access calls Linux exports
   (drm-kmod has them static in its dma-buf.c, which is built without
   these: RAINYDAY_DMABUF_MOD; ours are in drm/compat.c) */
#include_next <linux/dma-buf.h>
#ifndef RAINYDAY_DMABUF_MOD
int dma_buf_begin_cpu_access(struct dma_buf *dmabuf, enum dma_data_direction dir);
int dma_buf_end_cpu_access(struct dma_buf *dmabuf, enum dma_data_direction dir);
#endif

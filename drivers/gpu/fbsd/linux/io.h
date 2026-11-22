/* drivers/gpu/fbsd: LinuxKPI's, and devm_ioremap as Linux has it (an
   uncached mapping undone with the device; LinuxKPI's returns NULL, its
   drivers not calling it). Ours in drm/compat.c. */
#include_next <linux/io.h>
#ifndef RAINYDAY_DEVM_IOREMAP
#define RAINYDAY_DEVM_IOREMAP
void *rainyday_devm_ioremap(struct device *dev, resource_size_t offset, resource_size_t size);
#define devm_ioremap(dev, offset, size) rainyday_devm_ioremap(dev, offset, size)
#endif

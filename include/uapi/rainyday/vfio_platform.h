/* Rainyday: a device of the chip itself (no PCI) handed to a process:
   /dev/vfio/platform-N, dev/vfio_platform.c. Opened, it is the device's
   descriptor at once: no group and no container, which Linux's
   vfio-platform has. The rest is Linux's: VFIO_DEVICE_GET_INFO (flags:
   VFIO_DEVICE_FLAGS_PLATFORM), GET_REGION_INFO, GET_IRQ_INFO, SET_IRQS
   (index 0: a level, masked as it fires until VFIO_IRQ_SET_ACTION_UNMASK),
   RESET, and mmap at a region's offset. */
#ifndef RAINYDAY_UAPI_VFIO_PLATFORM_H
#define RAINYDAY_UAPI_VFIO_PLATFORM_H

#include <linux/types.h>
#include <linux/ioctl.h>

#ifndef VFIO_DEVICE_FLAGS_PLATFORM
#define VFIO_DEVICE_FLAGS_PLATFORM (1 << 2)
#endif

/* the regions */
#define RAINYDAY_VFIO_PLATFORM_REGS 0   /* its registers, uncached */
#define RAINYDAY_VFIO_PLATFORM_DMA  1   /* memory for its DMA: contiguous, not cached (write-combining:
                                           a barrier before telling the device), zeroed at each open */

struct rainyday_vfio_platform {
    __aligned_u64 dma_bus;              /* where the device sees region 1 */
    __aligned_u64 dma_size;
    char compatible[64];                /* its device tree name, as the kernel knows it */
};
#define RAINYDAY_VFIO_PLATFORM_INFO _IOR(';', 0xE8, struct rainyday_vfio_platform)

#endif

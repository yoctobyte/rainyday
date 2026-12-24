/* vfiodev: a PCI device owned by this process through Linux's VFIO (on
   Rainyday or Linux), for userland drivers. It hides the two ways VFIO works:
   with an IOMMU (type1: any memory, at bus addresses we choose) and
   without one (no-IOMMU: MAP_HUGETLB memory and its physical addresses
   from /proc/self/pagemap). What a driver, or rump's PCI hypercalls,
   needs: configuration space, BARs mapped, interrupts as eventfds, and DMA
   memory that is contiguous (to the device), aligned and does not cross a
   boundary, with its bus address. Thread-safe.
   Or a device of the chip itself (Rainyday's /dev/vfio/platform-N,
   rainyday/vfio_platform.h): BAR 0 is its registers, it has one
   interrupt, no configuration space (reads give all ones), and its DMA
   memory is the kernel's one piece of 2 MiB. */
#ifndef VFIODEV_H
#define VFIODEV_H

#include <stddef.h>
#include <stdint.h>

struct vfiodev;

/* the device: group the path of its group (/dev/vfio/N or noiommu-N; 0:
   the first there is), name its PCI address ("0000:00:04.0"; 0: the
   group's only device). 0 and errno set on failure; *why says where. */
struct vfiodev *vfiodev_open(const char *group, const char *name, const char **why);
void vfiodev_close(struct vfiodev *d);
const char *vfiodev_name(struct vfiodev *d);
const char *vfiodev_compatible(struct vfiodev *d);       /* a chip's device: its device tree name; a PCI one: "" */
int vfiodev_iommu(struct vfiodev *d);
int vfiodev_device_fd(struct vfiodev *d);       /* its VFIO device descriptor (to name it to the kernel: DRIHOST_DEVICE) */           /* 1: the IOMMU confines it */

uint32_t vfiodev_cfg_read32(struct vfiodev *d, int reg);
void vfiodev_cfg_write32(struct vfiodev *d, int reg, uint32_t v);
/* the same, width 1, 2 or 4 bytes as asked (a status register's
   write-one-to-clear bits want the exact width; a failed read: all ones) */
uint32_t vfiodev_cfg_read(struct vfiodev *d, int reg, int width);
void vfiodev_cfg_write(struct vfiodev *d, int reg, uint32_t v, int width);
/* bus mastering (its DMA) on or off. vfiodev_open leaves it off: a driver
   turns it on once it has stopped or reset the device, which may still be
   running on DMA addresses from an owner that died */
void vfiodev_bus_master(struct vfiodev *d, int on);

/* an I/O BAR (ports, not memory): there (0, its size) or not (-1); its
   ports read and written, width 1, 2 or 4 bytes at offset off (a failed
   read: all ones) */
int vfiodev_io_bar(struct vfiodev *d, int n, uint64_t *size);
uint32_t vfiodev_io_read(struct vfiodev *d, int n, int off, int width);
void vfiodev_io_write(struct vfiodev *d, int n, int off, int width, uint32_t v);
/* BAR n mapped (0: an I/O BAR, or none); its size; which BAR a physical
   address read from the BAR registers belongs to (-1: none) */
volatile void *vfiodev_bar(struct vfiodev *d, int n, uint64_t *size);
int vfiodev_bar_of(struct vfiodev *d, uint64_t pa, uint64_t *offset);
/* BAR n as VFIO has it, for a caller that maps it itself (with other
   caching: Rainyday's write-combining alias, RAINYDAY_VFIO_WC_OFFSET): its
   physical address, size, the device fd and the region's offset in it;
   *io 1 for an I/O BAR. -1: no BAR n */
int vfiodev_bar_info(struct vfiodev *d, int n, uint64_t *pa, uint64_t *size, int *fd, uint64_t *off, int *io);

/* interrupts: vector i (MSI-X, else MSI, else the INTx pin) raises the returned eventfd;
   -1 if there is no such vector */
int vfiodev_irq(struct vfiodev *d, int i);
int vfiodev_irq_count(struct vfiodev *d);
/* the interrupt handled (the device's cause cleared): with the INTx pin
   (no MSI), it is unmasked again; else nothing */
void vfiodev_irq_done(struct vfiodev *d, int i);
/* one vector the device raises by itself, for a driver that programs it as
   for its pin (rump's PCI, which knows nothing else): MSI, else the INTx
   pin, never MSI-X (whose table and cause mapping the driver must set up).
   Before the first vfiodev_irq; -1 if there is neither. */
int vfiodev_irq_single(struct vfiodev *d);

/* DMA memory: n bytes, aligned to align, not crossing boundary (0: no
   limit; both powers of two, align at most 2 MiB), zeroed; *bus its
   address for the device. 0 if there is none left. */
void *vfiodev_dma_alloc(struct vfiodev *d, size_t n, size_t align, size_t boundary, uint64_t *bus);
void vfiodev_dma_free(struct vfiodev *d, void *va, size_t n);
uint64_t vfiodev_dma_bus(struct vfiodev *d, const void *va);   /* 0: not DMA memory */
/* at least n bytes of DMA memory set up now, for a driver about to give up
   its privileges (without an IOMMU, finding the memory's addresses takes
   CAP_SYS_ADMIN); -1 if it could not */
int vfiodev_dma_reserve(struct vfiodev *d, size_t n);
/* other memory of ours given to the device (a memfd's shared mapping, which
   a client maps too), n bytes from page-aligned va: bus[] each page's
   address for the device (with an IOMMU, one range mapped for it; without,
   the pages' own, which the kernel does not move). 0, or -1. Undone by
   vfiodev_dma_unmap_user (bus0: bus[0]) before the memory goes. */
int vfiodev_dma_map_user(struct vfiodev *d, void *va, size_t n, uint64_t *bus);
void vfiodev_dma_unmap_user(struct vfiodev *d, void *va, size_t n, uint64_t bus0);

#endif

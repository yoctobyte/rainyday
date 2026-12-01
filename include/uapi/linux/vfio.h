/* Rainyday uapi: <linux/vfio.h>, the device gate (kernel/dev/vfio.c) as user
   space sees it: containers, groups and devices, a device's regions and
   interrupts, and type1 DMA mappings with an IOMMU. Numbers and layouts are
   Linux's (facts of its ABI, see PROVENANCE.md); the words are ours.

   Only what Rainyday implements is defined. What Linux has beyond it is listed
   in comments where it would go, so a program that needs it fails when it is
   compiled, not with ENOTTY when it runs. Shared by the kernel and the
   drivers, so the two cannot disagree. */
#ifndef RAINYDAY_UAPI_LINUX_VFIO_H
#define RAINYDAY_UAPI_LINUX_VFIO_H

#include <linux/types.h>
#include <sys/ioctl.h>                  /* _IO (the C library's; the kernel's own) */

#define VFIO_API_VERSION 0

/* IOMMU models (VFIO_CHECK_EXTENSION, VFIO_SET_IOMMU) */
#define VFIO_TYPE1_IOMMU   1
#define VFIO_TYPE1v2_IOMMU 3
#define VFIO_NOIOMMU_IOMMU 8            /* (without an IOMMU; trusted users only) */
/* not in Rainyday: VFIO_SPAPR_TCE_IOMMU 2, VFIO_DMA_CC_IOMMU 4, VFIO_EEH 5,
   VFIO_SPAPR_TCE_v2_IOMMU 7, VFIO_UNMAP_ALL 9, VFIO_UPDATE_VADDR 10 */

#define VFIO_TYPE ';'
#define VFIO_BASE 100

/* ---- the container: /dev/vfio/vfio ---- */
#define VFIO_GET_API_VERSION  _IO(VFIO_TYPE, VFIO_BASE + 0)
#define VFIO_CHECK_EXTENSION  _IO(VFIO_TYPE, VFIO_BASE + 1)     /* arg: a model; 1 if offered */
#define VFIO_SET_IOMMU        _IO(VFIO_TYPE, VFIO_BASE + 2)     /* arg: a model */

/* ---- a group: /dev/vfio/N (or noiommu-N) ---- */
struct vfio_group_status {
    __u32 argsz;
    __u32 flags;
};
#define VFIO_GROUP_FLAGS_VIABLE        (1 << 0)
#define VFIO_GROUP_FLAGS_CONTAINER_SET (1 << 1)

#define VFIO_GROUP_GET_STATUS      _IO(VFIO_TYPE, VFIO_BASE + 3)   /* struct vfio_group_status */
#define VFIO_GROUP_SET_CONTAINER   _IO(VFIO_TYPE, VFIO_BASE + 4)   /* int *: the container's fd */
#define VFIO_GROUP_UNSET_CONTAINER _IO(VFIO_TYPE, VFIO_BASE + 5)
#define VFIO_GROUP_GET_DEVICE_FD   _IO(VFIO_TYPE, VFIO_BASE + 6)   /* char *: "0000:BB:DD.F" */

/* ---- a device (the fd GET_DEVICE_FD returns) ---- */
struct vfio_device_info {
    __u32 argsz;
    __u32 flags;
    __u32 num_regions;
    __u32 num_irqs;
    __u32 cap_offset;                   /* (no capabilities in Rainyday: 0) */
    __u32 pad;
};
#define VFIO_DEVICE_FLAGS_RESET (1 << 0)
#define VFIO_DEVICE_FLAGS_PCI   (1 << 1)
/* not in Rainyday: the platform, AMBA, CCW, AP, FSL-MC and CDX buses (bits 2-6,
   8), VFIO_DEVICE_FLAGS_CAPS (bit 7) and the device info capabilities */
#define VFIO_DEVICE_GET_INFO _IO(VFIO_TYPE, VFIO_BASE + 7)

struct vfio_region_info {
    __u32 argsz;
    __u32 flags;
    __u32 index;                        /* in: which (VFIO_PCI_*_REGION_INDEX) */
    __u32 cap_offset;
    __aligned_u64 size;
    __aligned_u64 offset;               /* where pread/pwrite/mmap find it in the device fd */
};
#define VFIO_REGION_INFO_FLAG_READ  (1 << 0)
#define VFIO_REGION_INFO_FLAG_WRITE (1 << 1)
#define VFIO_REGION_INFO_FLAG_MMAP  (1 << 2)
#define VFIO_REGION_INFO_FLAG_CAPS  (1 << 3)   /* capabilities at cap_offset */
/* the capability chain: each a header, next its offset from the info's start (0: the last) */
struct vfio_info_cap_header {
    __u16 id;
    __u16 version;
    __u32 next;
};
/* a device-specific region's type (Rainyday has only this capability: no
   sparse mmap, MSI-X mappable or NVLink) */
#define VFIO_REGION_INFO_CAP_TYPE 1
struct vfio_region_info_cap_type {
    struct vfio_info_cap_header header;
    __u32 type;
    __u32 subtype;
};
#define VFIO_REGION_TYPE_PCI_VENDOR_TYPE (1U << 31)
#define VFIO_REGION_TYPE_PCI_VENDOR_MASK 0xffff
/* Intel's (type VFIO_REGION_TYPE_PCI_VENDOR_TYPE | 0x8086): the graphics
   OpRegion, read-only (ACPI's IGD mailboxes and the VBT, from config 0xFC
   ASLS); the extended VBT, when there is one, follows the 8 KiB at RVDA
   8 KiB (version 2.1, as Linux presents it) */
#define VFIO_REGION_SUBTYPE_INTEL_IGD_OPREGION 1
#define VFIO_DEVICE_GET_REGION_INFO _IO(VFIO_TYPE, VFIO_BASE + 8)

struct vfio_irq_info {
    __u32 argsz;
    __u32 flags;
    __u32 index;                        /* in: which (VFIO_PCI_*_IRQ_INDEX) */
    __u32 count;                        /* 0: the device has none of that kind */
};
#define VFIO_IRQ_INFO_EVENTFD    (1 << 0)
#define VFIO_IRQ_INFO_MASKABLE   (1 << 1)
#define VFIO_IRQ_INFO_AUTOMASKED (1 << 2)       /* (INTx: masked when it fires) */
#define VFIO_IRQ_INFO_NORESIZE   (1 << 3)
#define VFIO_DEVICE_GET_IRQ_INFO _IO(VFIO_TYPE, VFIO_BASE + 9)

/* one data kind and one action per call; data follows the header: nothing,
   count bytes (bool) or count int32 eventfds (-1: none for that vector) */
struct vfio_irq_set {
    __u32 argsz;
    __u32 flags;
    __u32 index;
    __u32 start;
    __u32 count;
    __u8 data[];
};
#define VFIO_IRQ_SET_DATA_NONE      (1 << 0)
#define VFIO_IRQ_SET_DATA_BOOL      (1 << 1)
#define VFIO_IRQ_SET_DATA_EVENTFD   (1 << 2)
#define VFIO_IRQ_SET_ACTION_MASK    (1 << 3)
#define VFIO_IRQ_SET_ACTION_UNMASK  (1 << 4)
#define VFIO_IRQ_SET_ACTION_TRIGGER (1 << 5)
#define VFIO_IRQ_SET_DATA_TYPE_MASK \
    (VFIO_IRQ_SET_DATA_NONE | VFIO_IRQ_SET_DATA_BOOL | VFIO_IRQ_SET_DATA_EVENTFD)
#define VFIO_IRQ_SET_ACTION_TYPE_MASK \
    (VFIO_IRQ_SET_ACTION_MASK | VFIO_IRQ_SET_ACTION_UNMASK | VFIO_IRQ_SET_ACTION_TRIGGER)
#define VFIO_DEVICE_SET_IRQS _IO(VFIO_TYPE, VFIO_BASE + 10)

#define VFIO_DEVICE_RESET _IO(VFIO_TYPE, VFIO_BASE + 11)       /* (a function-level reset) */

/* not in Rainyday, device ioctls 12-16 and on: VFIO_DEVICE_GET_PCI_HOT_RESET_INFO,
   VFIO_DEVICE_PCI_HOT_RESET, the GFX plane and dmabuf calls,
   VFIO_DEVICE_IOEVENTFD, VFIO_DEVICE_FEATURE (migration, power management,
   DMA logging), and binding through iommufd */

/* a PCI device's regions and interrupts, by index */
enum {
    VFIO_PCI_BAR0_REGION_INDEX,
    VFIO_PCI_BAR1_REGION_INDEX,
    VFIO_PCI_BAR2_REGION_INDEX,
    VFIO_PCI_BAR3_REGION_INDEX,
    VFIO_PCI_BAR4_REGION_INDEX,
    VFIO_PCI_BAR5_REGION_INDEX,
    VFIO_PCI_ROM_REGION_INDEX,
    VFIO_PCI_CONFIG_REGION_INDEX,
    VFIO_PCI_VGA_REGION_INDEX,
    VFIO_PCI_NUM_REGIONS = 9
};
enum {
    VFIO_PCI_INTX_IRQ_INDEX,
    VFIO_PCI_MSI_IRQ_INDEX,
    VFIO_PCI_MSIX_IRQ_INDEX,
    VFIO_PCI_ERR_IRQ_INDEX,             /* (none in Rainyday: count 0) */
    VFIO_PCI_REQ_IRQ_INDEX,             /* (none in Rainyday: count 0) */
    VFIO_PCI_NUM_IRQS
};

/* ---- type1: a container's DMA mappings, with an IOMMU ---- */
struct vfio_iommu_type1_info {
    __u32 argsz;
    __u32 flags;
    __aligned_u64 iova_pgsizes;         /* the page sizes a mapping may use */
    __u32 cap_offset;
    __u32 pad;
};
#define VFIO_IOMMU_INFO_PGSIZES (1 << 0)
/* not in Rainyday: VFIO_IOMMU_INFO_CAPS (bit 1) and its capabilities (usable
   IOVA ranges, migration, the DMA mapping count left) */
#define VFIO_IOMMU_GET_INFO _IO(VFIO_TYPE, VFIO_BASE + 12)

struct vfio_iommu_type1_dma_map {
    __u32 argsz;
    __u32 flags;
    __u64 vaddr;                        /* this process's memory ... */
    __u64 iova;                         /* ... at this device address */
    __u64 size;
};
#define VFIO_DMA_MAP_FLAG_READ  (1 << 0)        /* the device may read it */
#define VFIO_DMA_MAP_FLAG_WRITE (1 << 1)        /* the device may write it */
/* not in Rainyday: VFIO_DMA_MAP_FLAG_VADDR (bit 2) */
#define VFIO_IOMMU_MAP_DMA _IO(VFIO_TYPE, VFIO_BASE + 13)

struct vfio_iommu_type1_dma_unmap {
    __u32 argsz;
    __u32 flags;                        /* (none in Rainyday: 0) */
    __u64 iova;
    __u64 size;
    __u8 data[];
};
/* not in Rainyday: VFIO_DMA_UNMAP_FLAG_GET_DIRTY_BITMAP, _ALL, _VADDR (bits 0-2),
   and struct vfio_bitmap */
#define VFIO_IOMMU_UNMAP_DMA _IO(VFIO_TYPE, VFIO_BASE + 14)

/* not in Rainyday, container ioctls 15 and on: VFIO_IOMMU_ENABLE and _DISABLE
   (sPAPR), VFIO_IOMMU_DIRTY_PAGES, and the sPAPR TCE calls */

#endif

/* Before each of Linux's virtio and virtio-gpu files (drivers/gpu/virtio):
   what LinuxKPI lacks for them. No tracepoints in a process. */
#ifndef _RD_VIRTIO_H
#define _RD_VIRTIO_H
#include <linux/types.h>
#include <linux/pci.h>
#define _VIRTGPU_TRACE_H_
#define trace_virtio_gpu_cmd_queue(...) do { } while (0)
#define trace_virtio_gpu_cmd_response(...) do { } while (0)
/* linux/mod_devicetable.h's, which LinuxKPI's lacks */
struct virtio_device_id {
	__u32 device;
	__u32 vendor;
};
#define VIRTIO_DEV_ANY_ID	0xffffffff
#ifndef PCI_CAP_ID_VNDR
#define PCI_CAP_ID_VNDR		0x09	/* (FreeBSD's PCIY_VENDOR) */
#endif
/* linux/pci.h's, which LinuxKPI's lacks: the capability list's next entry
   of a kind after pos, and BAR regions by mask (the gate gave the process
   the whole device: nothing to claim) */
static inline u8 pci_find_next_capability(struct pci_dev *dev, u8 pos, int cap)
{
	u8 id, next;
	int ttl = 48;
	pci_read_config_byte(dev, pos + 1, &next);
	while (next >= 0x40 && ttl--) {
		next &= ~3;
		pci_read_config_byte(dev, next, &id);
		if (id == 0xff)
			break;
		if (id == cap)
			return next;
		pci_read_config_byte(dev, next + 1, &next);
	}
	return 0;
}
static inline int pci_request_selected_regions(struct pci_dev *dev, int bars, const char *name)
{
	(void)dev; (void)bars; (void)name;
	return 0;
}
static inline void pci_release_selected_regions(struct pci_dev *dev, int bars)
{
	(void)dev; (void)bars;
}
/* MODULE_DEVICE_TABLE(virtio, ...): no virtio bus in FreeBSD's newbus; the
   driver is found by drivers/gpu/virtio/virtio_bus.c's own table */
#define MODULE_DEVICE_TABLE_BUS_virtio(_bus, _table)
/* barriers: x86's (Linux's arch/x86 barrier.h) */
#ifndef virt_mb
#define virt_mb()	__asm__ __volatile__("mfence" ::: "memory")
#define virt_rmb()	__asm__ __volatile__("" ::: "memory")
#define virt_wmb()	__asm__ __volatile__("" ::: "memory")
#define virt_store_mb(var, value) do { WRITE_ONCE(var, value); virt_mb(); } while (0)
#endif
#ifndef dma_rmb
#define dma_rmb()	__asm__ __volatile__("" ::: "memory")
#define dma_wmb()	__asm__ __volatile__("" ::: "memory")
#endif
/* no Xen */
#define xen_domain()	1	/* (virtio_ring: the DMA API always, as above) */
/* cpumask_var_t: a mask itself (CONFIG_CPUMASK_OFFSTACK off) */
#ifndef cpumask_var_t
typedef cpumask_t cpumask_var_t[1];
#endif
/* the DMA API always (virtio_has_dma_quirk false): the device reaches only
   the gate's memory, so every address it is given must be a bus address
   the gate made (with no IOMMU, a page's physical one: what a VM's device
   without VIRTIO_F_ACCESS_PLATFORM takes too) */
#include <linux/virtio_config.h>
#undef virtio_has_dma_quirk
#define virtio_has_dma_quirk(vdev) ((void)(vdev), false)
/* MODULE_VERSION("x") as Linux has it (FreeBSD's takes two) */
#include <linux/module.h>
#undef MODULE_VERSION
#define MODULE_VERSION(...)
/* virtio_ring's path without the DMA API: never taken here (xen_domain), but
   compiled; it gets nothing */
#define alloc_pages_exact(size, gfp)	((void)(size), (void)(gfp), (void *)0)
#define free_pages_exact(p, size)	do { (void)(p); (void)(size); } while (0)
#ifndef virt_to_phys
#define virt_to_phys(p)			((phys_addr_t)(uintptr_t)(p))
#endif
/* interrupt affinity: one process, the gate's vectors; none to spread */
struct irq_affinity {
	unsigned int pre_vectors, post_vectors, nr_sets;
	unsigned int set_size[4];
	void (*calc_sets)(struct irq_affinity *, unsigned int nvecs);
	void *priv;
};
#define alloc_cpumask_var(m, gfp)	((void)(m), (void)(gfp), true)
#define zalloc_cpumask_var(m, gfp)	(memset((m), 0, sizeof(*(m))), true)
#define free_cpumask_var(m)		do { (void)(m); } while (0)
#ifndef cpumask_copy
#define cpumask_copy(d, s)		do { (void)(d); (void)(s); } while (0)
#endif
#define pci_alloc_irq_vectors_affinity(dev, min, max, flags, aff) \
	((void)(aff), pci_alloc_irq_vectors((dev), (min), (max), (flags) & ~PCI_IRQ_AFFINITY))
#ifndef PCI_IRQ_AFFINITY
#define PCI_IRQ_AFFINITY		(1 << 3)
#endif
#define irq_update_affinity_hint(irq, m)	((void)(irq), (void)(m), 0)
#define irq_set_affinity_and_hint(irq, m)	((void)(irq), (void)(m), 0)
#define pci_irq_get_affinity(dev, nr)	((void)(dev), (void)(nr), (const struct cpumask *)0)
/* no SR-IOV */
#ifndef PCI_EXT_CAP_ID_SRIOV
#define PCI_EXT_CAP_ID_SRIOV		0x10
#endif
#define pci_iov_vf_id(dev)		((void)(dev), -EINVAL)
#ifndef SMP_CACHE_BYTES
#define SMP_CACHE_BYTES			64
#endif
#define pci_vfs_assigned(dev)		((void)(dev), 0)
#define pci_iov_get_pf_drvdata(dev, drv) ((void)(dev), (void)(drv), ERR_PTR(-EINVAL))
#ifndef data_race
#define data_race(expr)			(expr)
#endif
#define dma_need_sync(dev, addr)	((void)(dev), (void)(addr), false)
#endif

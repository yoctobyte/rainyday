/* Rainyday: the IOMMU, one interface with a backend per arch (x86-64: Intel
   VT-d, arch/x86_64/vtd.c; aarch64: SMMUv3, arch/aarch64/smmu.c; the
   IOMMU unit). Devices the kernel drives go
   through untranslated; a device kept for the device gate (dev/vfio.c)
   can reach nothing until it is attached to a domain, and then only what
   is mapped there. Without the unit, or without the hardware, there is no
   IOMMU (iommu_present() is 0) and the gate falls back per
   docs/design.md. */
#ifndef RAINYDAY_DEV_IOMMU_H
#define RAINYDAY_DEV_IOMMU_H

#include <stdint.h>
#include "config.h"

struct pci_dev;
struct iommu_domain;

#define IOMMU_WRITE 1                   /* the device may write the page (it may always read it) */

#ifdef CONFIG_IOMMU
int iommu_param(const char *s);         /* intel_iommu=off, intel_iommu=rmrr:BB:DD.F@BASE+SIZE */
/* p's nth reserved memory region (the DMAR's RMRRs): base and last byte;
   -1 when there is no nth */
int iommu_rmrr(const struct pci_dev *p, int n, uint64_t *base, uint64_t *limit);
void iommu_init(void);                  /* after the PCI devices are known */
void iommu_shutdown(void);              /* power off or restart: translation off */
void iommu_resume(void);                /* after suspend to RAM: the units set up again */
int iommu_present(void);
int iommu_covers(const struct pci_dev *p);     /* p's DMA goes through it (present: not all's must) */
uint64_t iommu_iova_limit(void);        /* the first address a domain cannot map */
struct iommu_domain *iommu_domain_new(void);
void iommu_domain_free(struct iommu_domain *d, void (*leaf)(uint64_t pa));   /* leaf: each page still mapped */
int iommu_map(struct iommu_domain *d, uint64_t iova, uint64_t pa, int flags);   /* one page; -EEXIST */
uint64_t iommu_unmap(struct iommu_domain *d, uint64_t iova);   /* the page that was there, or 0 */
void iommu_flush(void);                 /* after maps and unmaps, before the device uses them */
int iommu_attach(struct iommu_domain *d, const struct pci_dev *p);
void iommu_detach(const struct pci_dev *p);    /* blocked again */
void iommu_pass(const struct pci_dev *p);      /* untranslated again (a device back from the gate) */
/* the invariants unit's: each page d maps; what p's DMA goes through
   (0 blocked, 1 d's tables, 2 untranslated, -1 anything else) */
void iommu_domain_each(struct iommu_domain *d, void (*leaf)(uint64_t pa, void *arg), void *arg);
int iommu_context_is(const struct pci_dev *p, const struct iommu_domain *d);
/* where p writes its message interrupts, if they are translated as its DMA is (ARM: smmu.c) */
void iommu_msi_address(const struct pci_dev *p, uint64_t *address);
/* interrupt remapping (where the hardware has it): on once the APICs are,
   before the PCI drivers; then every message and I/O APIC entry is a
   handle into the IOMMU's table, which checks who sent it */
void iommu_irq_init(void);
/* before the first driver: one that starts out refusing all DMA lets it through */
void iommu_open(void);
/* vec's message from the PCI device sid (bus << 8 | dev << 3 | fn): -1 if
   interrupts are not remapped */
int iommu_irq_msi(int vec, int sid, uint64_t *address, uint32_t *data);
/* interrupts remapped, every source checked (an I/O APIC the DMAR does not
   name leaves remapping off): a gated device can raise only its own */
int iommu_irq_remapped(void);
/* vec freed: its entry cleared (its old source's messages refused) */
void iommu_irq_free(int vec);
/* an I/O APIC entry (I/O APIC ioapic_id), rewritten to go through the
   table: -1 if interrupts are not remapped */
int iommu_irq_ioapic(int ioapic_id, uint32_t *lo, uint32_t *hi);
#else
static inline int iommu_param(const char *s) { (void)s; return -1; }
static inline void iommu_init(void) {}
static inline void iommu_shutdown(void) {}
static inline void iommu_resume(void) {}
static inline int iommu_present(void) { return 0; }
static inline int iommu_covers(const struct pci_dev *p) { (void)p; return 0; }
static inline int iommu_rmrr(const struct pci_dev *p, int n, uint64_t *base, uint64_t *limit) { (void)p; (void)n; (void)base; (void)limit; return -1; }
static inline uint64_t iommu_iova_limit(void) { return 0; }
static inline struct iommu_domain *iommu_domain_new(void) { return 0; }
static inline void iommu_domain_free(struct iommu_domain *d, void (*leaf)(uint64_t pa)) { (void)d; (void)leaf; }
static inline int iommu_map(struct iommu_domain *d, uint64_t iova, uint64_t pa, int flags)
{ (void)d; (void)iova; (void)pa; (void)flags; return -19; }
static inline uint64_t iommu_unmap(struct iommu_domain *d, uint64_t iova) { (void)d; (void)iova; return 0; }
static inline void iommu_flush(void) {}
static inline int iommu_attach(struct iommu_domain *d, const struct pci_dev *p) { (void)d; (void)p; return -19; }
static inline void iommu_detach(const struct pci_dev *p) { (void)p; }
static inline void iommu_pass(const struct pci_dev *p) { (void)p; }
static inline void iommu_domain_each(struct iommu_domain *d, void (*leaf)(uint64_t pa, void *arg), void *arg)
{ (void)d; (void)leaf; (void)arg; }
static inline int iommu_context_is(const struct pci_dev *p, const struct iommu_domain *d) { (void)p; (void)d; return 2; }
static inline void iommu_msi_address(const struct pci_dev *p, uint64_t *address) { (void)p; (void)address; }
static inline void iommu_irq_init(void) {}
static inline void iommu_open(void) {}
static inline int iommu_irq_msi(int vec, int sid, uint64_t *address, uint32_t *data)
{ (void)vec; (void)sid; (void)address; (void)data; return -1; }
static inline void iommu_irq_free(int vec) { (void)vec; }
static inline int iommu_irq_remapped(void) { return 0; }
static inline int iommu_irq_ioapic(int ioapic_id, uint32_t *lo, uint32_t *hi)
{ (void)ioapic_id; (void)lo; (void)hi; return -1; }
#endif

#endif

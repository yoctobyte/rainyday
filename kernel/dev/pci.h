/* Rainyday: PCI devices (dev/pci.c; configuration-space access and MSI
   messages per arch, asm/pci.h). */
#ifndef RAINYDAY_DEV_PCI_H
#define RAINYDAY_DEV_PCI_H

#include <stdint.h>
#include "config.h"

struct pci_dev {
    uint8_t bus, dev, fn;
    uint16_t vendor, device;
    uint8_t irq;                /* the legacy interrupt line (PIC) */
};

#ifdef CONFIG_PCI
int pci_present(void);                    /* 0: no PCI bus (or pci=off) */
void pci_disable(void);
uint32_t pci_read32(const struct pci_dev *d, uint8_t off);
void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v);
int pci_find(uint16_t vendor, uint16_t device, struct pci_dev *out);
int pci_find_nth(uint16_t vendor, uint16_t device, int nth, struct pci_dev *out);
int pci_find_class(uint32_t class_code, int nth, struct pci_dev *out);   /* class, subclass, interface */
void pci_enable_io_and_dma(const struct pci_dev *d);
void pci_enable_mem_and_dma(const struct pci_dev *d);
void pci_dma_off_all(void);              /* power off or restart: bus mastering off everywhere */
int pci_cap(const struct pci_dev *d, uint8_t id);   /* a capability's offset; 0: none */
int pci_irq(const struct pci_dev *d, void (*fn)(void));   /* MSI if it can, else its line; 1: MSI */
uint32_t pci_bar(const struct pci_dev *d, int n);
uint64_t pci_bar_addr(const struct pci_dev *d, int n);   /* a memory BAR, 64-bit ones whole; 0: I/O or none */
int pci_msix(const struct pci_dev *d, void (*fn)(void));   /* MSI-X entry 0 to fn; 1: on */
void pci_line_irq(const struct pci_dev *d, void (*fn)(void));   /* its INTx line to fn (ACPI's routing; a hot-added one has no line register set) */
int pci_msix_vec(const struct pci_dev *d, void (*fn)(void), int *vec);   /* the same; *vec its vector */
void pci_msix_off(const struct pci_dev *d, int vec);     /* MSI-X off, that vector freed */
int pci_reserve_ids(const char *s);              /* vfio-pci.ids=: kept for the gate */
int pci_find_reserved(int nth, struct pci_dev *out);
uint64_t pci_bar_size(const struct pci_dev *d, int n);   /* 0: none */
int pci_flr(const struct pci_dev *d);            /* function-level reset begun; -1: cannot */
int pci_nth(int nth, struct pci_dev *out);       /* any function, in bus order */
void pci_claim(const struct pci_dev *d, const char *driver);   /* a kernel driver took it */
const char *pci_driver(const struct pci_dev *d); /* its driver's name ("vfio-pci": the gate's); 0: none */
/* suspend to RAM: a kernel driver's hooks for its (claimed) device; arg is theirs */
void pci_set_pm(const struct pci_dev *d, void (*suspend)(void *), void (*resume)(void *), void *arg);
/* a kernel driver that can let its device go (an eject, sysfs's unbind):
   release returns 0 when it has (the device quiet, its interface gone) */
void pci_set_release(const struct pci_dev *d, int (*release)(void *), void *arg);
int pci_release(const struct pci_dev *d);       /* 0: let go (or no driver); -EBUSY: its driver cannot */
/* a kernel driver offered each function hot-added: 0 when it took it */
void pci_hot_driver(int (*probe)(const struct pci_dev *d));
void pci_hot_probe(const struct pci_dev *d);    /* (hotplug.c: a function came) */
int pci_irq_vec(const struct pci_dev *d, void (*fn)(void), int *vec);   /* pci_irq; *vec: its MSI vector, -1: a line */
void pci_irq_off(const struct pci_dev *d, int vec);     /* the MSI pci_irq_vec gave off and freed */
int pci_pm_suspend(void);               /* -EBUSY: a driver without a resume */
int pci_pm_suspend_except(void *keep);   /* the same, but the driver with that suspend argument left going */
void pci_pm_resume(void);
void pci_groups_init(void);                      /* isolation groups (the IOMMU's, once it is on) */
int pci_group(const struct pci_dev *d);          /* its isolation group; -1: none (no IOMMU) */
int pci_group_size(int group);                   /* the functions in it */
int pci_secondary(const struct pci_dev *d);   /* the bus behind a bridge; -1: none */
int pci_slot_add(int bus, int dev, int *out, int max);    /* hotplug: the functions new in a slot (their places, pci_nth's) */
int pci_slot_funcs(int bus, int dev, int *out, int max);  /* the functions known in it */
void pci_gone(int i);                            /* the function at place i left */
int pci_hot_add(int bus, int dev);               /* dev/hotplug.c: a slot's new functions found, told to sysfs */
int pci_hot_remove(int bus, int dev, int forced);    /* its functions let go; -1: a driver holds one */
void pci_line_set(const struct pci_dev *d);     /* arch: the line of a function that came, in its register (where no firmware writes it) */
void pciehp_init(void);                          /* PCIe ports' own hotplug slots */
void pci_suspend_all(void);                      /* S3: every function's configuration kept */
void pci_resume_all(void);                       /* and put back */
void pci_resume_dev(const struct pci_dev *d);    /* one function's, again (after a reset) */

#else   /* no PCI: nothing is ever found */
static inline int pci_present(void) { return 0; }
static inline void pci_disable(void) {}
static inline uint32_t pci_read32(const struct pci_dev *d, uint8_t off) { (void)d; (void)off; return 0xFFFFFFFFu; }
static inline void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v) { (void)d; (void)off; (void)v; }
static inline int pci_find(uint16_t vendor, uint16_t device, struct pci_dev *out) { (void)vendor; (void)device; (void)out; return -1; }
static inline int pci_find_nth(uint16_t vendor, uint16_t device, int nth, struct pci_dev *out) { (void)vendor; (void)device; (void)nth; (void)out; return -1; }
static inline int pci_find_class(uint32_t class_code, int nth, struct pci_dev *out) { (void)class_code; (void)nth; (void)out; return -1; }
static inline void pci_enable_io_and_dma(const struct pci_dev *d) { (void)d; }
static inline void pci_enable_mem_and_dma(const struct pci_dev *d) { (void)d; }
static inline void pci_dma_off_all(void) { }
static inline int pci_cap(const struct pci_dev *d, uint8_t id) { (void)d; (void)id; return 0; }
static inline int pci_irq(const struct pci_dev *d, void (*fn)(void)) { (void)d; (void)fn; return -1; }
static inline uint32_t pci_bar(const struct pci_dev *d, int n) { (void)d; (void)n; return 0; }
static inline uint64_t pci_bar_addr(const struct pci_dev *d, int n) { (void)d; (void)n; return 0; }
static inline int pci_msix(const struct pci_dev *d, void (*fn)(void)) { (void)d; (void)fn; return 0; }
static inline int pci_msix_vec(const struct pci_dev *d, void (*fn)(void), int *vec) { (void)d; (void)fn; (void)vec; return 0; }
static inline void pci_line_irq(const struct pci_dev *d, void (*fn)(void)) { (void)d; (void)fn; }
static inline void pci_msix_off(const struct pci_dev *d, int vec) { (void)d; (void)vec; }
static inline int pci_reserve_ids(const char *s) { (void)s; return -1; }
static inline int pci_find_reserved(int nth, struct pci_dev *out) { (void)nth; (void)out; return -1; }
static inline uint64_t pci_bar_size(const struct pci_dev *d, int n) { (void)d; (void)n; return 0; }
static inline int pci_flr(const struct pci_dev *d) { (void)d; return -1; }
static inline int pci_nth(int nth, struct pci_dev *out) { (void)nth; (void)out; return -1; }
static inline void pci_claim(const struct pci_dev *d, const char *driver) { (void)d; (void)driver; }
static inline const char *pci_driver(const struct pci_dev *d) { (void)d; return 0; }
static inline void pci_set_pm(const struct pci_dev *d, void (*s)(void *), void (*r)(void *), void *a)
{ (void)d; (void)s; (void)r; (void)a; }
static inline void pci_set_release(const struct pci_dev *d, int (*r)(void *), void *a) { (void)d; (void)r; (void)a; }
static inline int pci_release(const struct pci_dev *d) { (void)d; return 0; }
static inline void pci_hot_driver(int (*probe)(const struct pci_dev *d)) { (void)probe; }
static inline void pci_hot_probe(const struct pci_dev *d) { (void)d; }
static inline int pci_pm_suspend(void) { return 0; }
static inline int pci_pm_suspend_except(void *keep) { (void)keep; return 0; }
static inline void pci_pm_resume(void) {}
static inline void pci_groups_init(void) {}
static inline int pci_group(const struct pci_dev *d) { (void)d; return -1; }
static inline int pci_group_size(int group) { (void)group; return 0; }
static inline int pci_slot_add(int bus, int dev, int *out, int max) { (void)bus; (void)dev; (void)out; (void)max; return 0; }
static inline int pci_slot_funcs(int bus, int dev, int *out, int max) { (void)bus; (void)dev; (void)out; (void)max; return 0; }
static inline void pci_gone(int i) { (void)i; }
static inline int pci_hot_add(int bus, int dev) { (void)bus; (void)dev; return 0; }
static inline int pci_hot_remove(int bus, int dev, int forced) { (void)bus; (void)dev; (void)forced; return 0; }
static inline void pciehp_init(void) {}
static inline void pci_suspend_all(void) {}
static inline void pci_resume_all(void) {}
static inline void pci_resume_dev(const struct pci_dev *d) { (void)d; }
#endif

#endif

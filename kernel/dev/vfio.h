/* Rainyday: the device gate, Linux's VFIO (dev/vfio.c, the VFIO unit). */
#ifndef RAINYDAY_DEV_VFIO_H
#define RAINYDAY_DEV_VFIO_H

#include <stdint.h>
#include "config.h"

struct file;

#ifdef CONFIG_VFIO
int vfio_noiommu_param(const char *s);           /* vfio.enable_unsafe_noiommu_mode= */
int vfio_check_bar_param(const char *s);         /* vfio.check_bar= (a test: verdicts logged) */
const char *vfio_audit(void (*leaf)(uint64_t pa, void *arg), void *arg, const char **bad);   /* the invariants unit's */
void vfio_init(void);                            /* after the kernel's drivers */
void vfio_make_nodes(void);                      /* /dev/vfio/... */
struct pci_dev;
int vfio_bind(const struct pci_dev *d);          /* after boot: an unclaimed device to the gate */
int vfio_unbind(const struct pci_dev *d);        /* a gated device nobody holds back to the kernel (no driver) */
int vfio_busy(const struct pci_dev *d);          /* a driver process has it open */
int vfio_pm_suspend(void);                       /* the driver processes asked to leave their devices quiet */
void vfio_pm_resume(int slept);                  /* ... and told they are theirs again */
void vfio_pm_reset_slept(void);                  /* after a hibernation: theirs reset first (the firmware booted) */
uint32_t vfio_pm_timeout(void);                  /* how long they are waited for (ms) */
void vfio_pm_set_timeout(uint32_t ms);
int vfio_open(uint32_t rdev, struct file **out, int flags);
long vfio_cont_ioctl(struct file *f, uint64_t req, unsigned long arg);
long vfio_group_ioctl(struct file *f, uint64_t req, unsigned long arg);
long vfio_dev_ioctl(struct file *f, uint64_t req, unsigned long arg);
long vfio_dev_rw(struct file *f, uint64_t *off, void *buf, uint64_t n, int write);
long vfio_dev_mmap(struct file *f, uint64_t len, int prot, uint64_t off);
struct pci_dev;
int vfio_dev_pci(struct file *f, struct pci_dev *out);   /* the PCI function it is; -1: not a gated device */
uint64_t vfio_dev_phys(struct file *f, uint64_t off, uint64_t len, int *wc);   /* a region offset's address (*wc: its WC alias); 0: none */
void vfio_cont_close(struct file *f);
void vfio_group_close(struct file *f);
void vfio_dev_close(struct file *f);
#else
static inline int vfio_noiommu_param(const char *s) { (void)s; return -1; }
static inline int vfio_check_bar_param(const char *s) { (void)s; return -1; }
static inline const char *vfio_audit(void (*leaf)(uint64_t pa, void *arg), void *arg, const char **bad)
{ (void)leaf; (void)arg; *bad = 0; return 0; }
static inline void vfio_init(void) {}
static inline void vfio_make_nodes(void) {}
struct pci_dev;
static inline int vfio_bind(const struct pci_dev *d) { (void)d; return -19; }
static inline int vfio_unbind(const struct pci_dev *d) { (void)d; return -19; }
static inline int vfio_busy(const struct pci_dev *d) { (void)d; return 0; }
static inline int vfio_pm_suspend(void) { return 0; }
static inline void vfio_pm_resume(int slept) { (void)slept; }
static inline void vfio_pm_reset_slept(void) {}
static inline uint32_t vfio_pm_timeout(void) { return 20000; }
static inline void vfio_pm_set_timeout(uint32_t ms) { (void)ms; }
static inline int vfio_open(uint32_t rdev, struct file **out, int flags) { (void)rdev; (void)out; (void)flags; return -19; }
static inline long vfio_cont_ioctl(struct file *f, uint64_t req, unsigned long arg) { (void)f; (void)req; (void)arg; return -25; }
static inline long vfio_group_ioctl(struct file *f, uint64_t req, unsigned long arg) { (void)f; (void)req; (void)arg; return -25; }
static inline long vfio_dev_ioctl(struct file *f, uint64_t req, unsigned long arg) { (void)f; (void)req; (void)arg; return -25; }
static inline long vfio_dev_rw(struct file *f, uint64_t *off, void *buf, uint64_t n, int write)
{ (void)f; (void)off; (void)buf; (void)n; (void)write; return -19; }
struct pci_dev;
static inline int vfio_dev_pci(struct file *f, struct pci_dev *out) { (void)f; (void)out; return -1; }
static inline uint64_t vfio_dev_phys(struct file *f, uint64_t off, uint64_t len, int *wc) { (void)f; (void)off; (void)len; (void)wc; return 0; }
static inline long vfio_dev_mmap(struct file *f, uint64_t len, int prot, uint64_t off)
{ (void)f; (void)len; (void)prot; (void)off; return -19; }
static inline void vfio_cont_close(struct file *f) { (void)f; }
static inline void vfio_group_close(struct file *f) { (void)f; }
static inline void vfio_dev_close(struct file *f) { (void)f; }
#endif

#endif

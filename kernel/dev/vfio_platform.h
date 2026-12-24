/* Rainyday: the device gate for devices of the chip itself (dev/vfio_platform.c, the VFIO_PLATFORM unit). */
#ifndef RAINYDAY_DEV_VFIO_PLATFORM_H
#define RAINYDAY_DEV_VFIO_PLATFORM_H

#include <stdint.h>
#include "config.h"

struct file;

#define VFIO_PLAT_MINOR 128             /* /dev/vfio/platform-N: VFIO_GROUP_MAJOR, minor 128 + N */

#ifdef CONFIG_VFIO_PLATFORM
int vfio_plat_noiommu_param(const char *s);     /* vfio.enable_unsafe_noiommu_mode= */
void vfio_plat_init(void);                      /* the devices asm/vfio_platform.h names, and their nodes */
int vfio_plat_open(uint32_t rdev, struct file **out, int flags);
long vfio_plat_ioctl(struct file *f, uint64_t req, unsigned long arg);
long vfio_plat_mmap(struct file *f, uint64_t len, int prot, uint64_t off);
void vfio_plat_close(struct file *f);
#else
static inline int vfio_plat_noiommu_param(const char *s) { (void)s; return -1; }
static inline void vfio_plat_init(void) {}
static inline int vfio_plat_open(uint32_t rdev, struct file **out, int flags) { (void)rdev; (void)out; (void)flags; return -19; }
static inline long vfio_plat_ioctl(struct file *f, uint64_t req, unsigned long arg) { (void)f; (void)req; (void)arg; return -25; }
static inline long vfio_plat_mmap(struct file *f, uint64_t len, int prot, uint64_t off) { (void)f; (void)len; (void)prot; (void)off; return -19; }
static inline void vfio_plat_close(struct file *f) { (void)f; }
#endif

#endif

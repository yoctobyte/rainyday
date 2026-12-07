/* drivers/gpu: the hypercalls, what the kernel side (kern/, LinuxKPI, DRM)
   asks of the process it runs in (host/hc.c). Plain C types only: both
   sides include this, one with FreeBSD's headers, one with glibc's. As
   rump's rumpuser. */
#ifndef RAINYDAY_GPU_HC_H
#define RAINYDAY_GPU_HC_H
#include <stddef.h>

/* memory */
void *hc_malloc(size_t n);                      /* 0: none */
void *hc_realloc(void *p, size_t n);
void *hc_aligned(size_t align, size_t n);       /* align a power of two */
void hc_free(void *p);
size_t hc_usable(const void *p);

/* threads: fn(arg) on a new one; the kernel side sets up its curthread */
int hc_thread(void (*fn)(void *), void *arg);   /* 0, or -1 */
void hc_yield(void);
int hc_ncpus(void);
long hc_physmem_pages(void);

/* waiting on a word (futex): sleeps while *addr == val, at most
   timeout_ns (< 0: no limit); 0 woken (or the value differed), 1 timed out */
int hc_wait(volatile int *addr, int val, long long timeout_ns);
void hc_wake(volatile int *addr, int n);        /* n < 0: all */

/* time */
long long hc_now_ns(void);                      /* monotonic, since some start */
long long hc_realtime_ns(void);                 /* the wall clock */

/* output, and the end */
/* device memory: the gate's region (registered by the PCI side) holding
   [pa, pa + len) mapped, write-combining if wc; 0 if none holds it */
/* va (one of hc_mapdev's mappings): its descriptor and the offset there; 0, or -1 */
int hc_dev_where(const void *va, size_t len, int *fd, long long *off);
int hc_pci_devfd(void);
int hc_dev_region_wc(unsigned long long pa, size_t len, int *fd, long long *off);
void *hc_mapdev(unsigned long long pa, size_t len, int wc);
void hc_unmapdev(void *va, size_t len);
/* (the PCI side's: a region, 0 or -1 if the table is full; wcoff -1: none) */
int hc_devregion_add(unsigned long long pa, unsigned long long len, int fd, long long off, long long wcoff);

/* a memfd of len bytes, mapped (*va); the fd, or -1. GEM objects' memory */
int hc_memfd(size_t len, void **va);
void hc_memfd_free(int fd, void *va, size_t len);
/* the memfd (made by hc_memfd) holding [va, va+len): 0, *fd and *off; or -1 */
int hc_memfd_where(const void *va, size_t len, int *fd, long long *off);

/* the PCI device (host/pci.c): opened (1, or 0 and *why), its address,
   its configuration space (width 1, 2 or 4) */
int hc_pci_open(const char **why);
void hc_pci_loc(int *domain, int *bus, int *slot, int *func);
unsigned hc_pci_cfg_read(int reg, int width);
/* another function on the gated device's bus, read-only, as gpud copied it
   (i915: the host bridge, the ISA bridge): 1 and *v, or 0 (not shown) */
int hc_pci_ro_read(int slot, int func, int reg, int width, unsigned *v);
void hc_pci_cfg_write(int reg, unsigned v, int width);
const char *hc_pci_name(void);

/* DMA memory (host/pci.c): the device's, real bus addresses; zeroed.
   hc_dma_free: 1 if it was DMA memory (freed), 0 if not; hc_dma_bus: the
   bus address of a contiguous range of it, 0 if it is not DMA memory;
   hc_dma_ready: a device is open (allocations come from it) */
void *hc_dma_alloc(size_t len, size_t align, size_t boundary, unsigned long long *bus);
int hc_dma_free(void *va, size_t len);
unsigned long long hc_dma_bus(const void *va, size_t len);
int hc_dma_ready(void);
/* other memory given to the device (a GEM object's memfd mapping, which a
   client maps too): bus[] each page's bus address; 0, or -1.
   hc_dma_unmap_user before the memory goes (bus0: bus[0]) */
int hc_dma_map_user(void *va, size_t len, unsigned long long *bus);
void hc_dma_unmap_user(void *va, size_t len, unsigned long long bus0);

/* a device region that is memory of ours (host/pci.c's ROM copy) */
int hc_devregion_add_mem(unsigned long long pa, unsigned long long len, void *mem);
/* the device's ROM (its video BIOS), if the host has one: its copy, *len
   (at least 128 KiB, zero-padded) */
const void *hc_pci_rom(size_t *len);

/* a firmware image: the file name under GPU_FIRMWARE (default
   /lib/firmware), loaded (hc_free); 0 if there is none */
void *hc_firmware(const char *name, size_t *len);

/* the device's interrupt (host/pci.c): there (1) or not; waited for up to
   ms (1: it fired); handled (hc_pci_irq_done: an INTx pin unmasked) */
int hc_pci_irq(void);
int hc_pci_irq_wait(int ms);
void hc_pci_irq_done(void);

void hc_write(const char *s, size_t n);         /* the log (stderr) */
void hc_panic(const char *msg) __attribute__((noreturn));
const char *hc_getenv(const char *name);
#endif

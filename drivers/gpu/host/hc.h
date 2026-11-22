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
void *hc_mapdev(unsigned long long pa, size_t len, int wc);
void hc_unmapdev(void *va, size_t len);
/* (the PCI side's: a region, 0 or -1 if the table is full; wcoff -1: none) */
int hc_devregion_add(unsigned long long pa, unsigned long long len, int fd, long long off, long long wcoff);

/* a memfd of len bytes, mapped (*va); the fd, or -1. GEM objects' memory */
int hc_memfd(size_t len, void **va);
void hc_memfd_free(int fd, void *va, size_t len);

/* the PCI device (host/pci.c): opened (1, or 0 and *why), its address,
   its configuration space (width 1, 2 or 4) */
int hc_pci_open(const char **why);
void hc_pci_loc(int *domain, int *bus, int *slot, int *func);
unsigned hc_pci_cfg_read(int reg, int width);
void hc_pci_cfg_write(int reg, unsigned v, int width);
const char *hc_pci_name(void);

void hc_write(const char *s, size_t n);         /* the log (stderr) */
void hc_panic(const char *msg) __attribute__((noreturn));
const char *hc_getenv(const char *name);
#endif

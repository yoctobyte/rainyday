/* rumphost: the host side of a rump kernel that drives one PCI device
   through the device gate (vfiodev), shared by rumpnic and rumpusb: the
   rump kernel's memory (all of it the gate's DMA memory: NetBSD's drivers
   give a device the bus address of any kernel memory) and rump's PCI
   hypercalls (rumpcomp_pci_*: configuration space, BARs, the one interrupt
   by a thread, DMA memory). Taken out of rumpnic.c. Set rumphost_gate (and
   rumphost_who, for messages) before rump_init. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <time.h>
#include <rump/rump.h>
#include <rump/rumpuser_component.h>
#include "vfiodev.h"
#include "rumphost.h"

/* dlopen, for librumpuser alone (linked with -Wl,--wrap=dlopen): these
   drivers are static, and rumpuser_dl_bootstrap tells a static glibc
   program by a link map of one object. With a vDSO (Rainyday's since
   ticket 0096, as Linux's) glibc lists it as a second, and librumpuser
   then walked the static program's dynamic section that is not there:
   SIGSEGV at start (ticket 0082's soak). dlopen(NULL) answering NULL is its
   own "statically linked" way out; nothing else here loads anything.
   (Around NetBSD's code, not a patch to it: the owner's rule.) */
void *__wrap_dlopen(const char *file, int mode)
{
    (void)file;
    (void)mode;
    return NULL;
}

struct vfiodev *rumphost_gate;
const char *rumphost_who = "rump";
#define gate rumphost_gate

/* ---- the rump kernel's memory: the gate's DMA memory ---- */

#define DMA_MAX (2u << 20)              /* (vfiodev's largest piece) */

int rumpuser_malloc(size_t howmuch, int alignment, void **memp)
{
    size_t align = alignment ? (size_t)alignment : sizeof(void *);
    void *p = howmuch <= DMA_MAX && align <= DMA_MAX ? vfiodev_dma_alloc(gate, howmuch, align, 0, 0) : 0;
    if (!p) {
        fprintf(stderr, "%s: no DMA memory for %zu bytes (aligned %zu)\n", rumphost_who, howmuch, align);
        return ENOMEM;
    }
    *memp = p;
    return 0;
}

void rumpuser_free(void *ptr, size_t size)
{
    vfiodev_dma_free(gate, ptr, size);
}

int rumpuser_anonmmap(void *prefaddr, size_t size, int alignbit, int exec, void **memp)
{
    (void)alignbit;                     /* (as librumpuser on a host without MAP_ALIGNED) */
    void *m = mmap(prefaddr, size, PROT_READ | PROT_WRITE | (exec ? PROT_EXEC : 0),
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED)
        return errno;
    *memp = m;
    return 0;
}

void rumpuser_unmap(void *addr, size_t len)
{
    munmap(addr, len);
}

/* ---- PCI: the one gated device, as bus 0, device 0, function 0 ---- */

struct rumpcomp_pci_dmaseg {
    unsigned long ds_pa, ds_len, ds_vacookie;
};

static int ours(unsigned bus, unsigned dev, unsigned fun) { return bus == 0 && dev == 0 && fun == 0; }

int rumpcomp_pci_confread(unsigned bus, unsigned dev, unsigned fun, int reg, unsigned int *v)
{
    *v = ours(bus, dev, fun) ? vfiodev_cfg_read32(gate, reg) : 0xFFFFFFFFu;
    return 0;
}

int rumpcomp_pci_confwrite(unsigned bus, unsigned dev, unsigned fun, int reg, unsigned int v)
{
    if (ours(bus, dev, fun))
        vfiodev_cfg_write32(gate, reg, v);
    return 0;
}

/* a BAR, by the address the driver read from it */
void *rumpcomp_pci_map(unsigned long addr, unsigned long len)
{
    uint64_t off, size;
    int n = vfiodev_bar_of(gate, addr, &off);
    volatile uint8_t *b = n < 0 ? 0 : vfiodev_bar(gate, n, &size);
    if (!b || off > size || len > size - off) {     /* (no wrap: 0038) */
        fprintf(stderr, "%s: no BAR at %#lx (%lu bytes): BAR %d, offset %#lx, size %#lx\n", rumphost_who, addr, len,
                n, (unsigned long)(n < 0 ? 0 : off), (unsigned long)(b ? size : 0));
        return 0;
    }
    return (void *)(b + off);
}

/* NetBSD's paravirt_membar_sync (a full barrier against a hypervisor's
   view, for virtio's rings): its arch code, which rump has none of */
void rumpns_paravirt_membar_sync(void);
void rumpns_paravirt_membar_sync(void)
{
    __sync_synchronize();
}

static int (*irq_handler)(void *);
static void *irq_arg;

int rumpcomp_pci_irq_map(unsigned bus, unsigned dev, unsigned fun, int line, unsigned cookie)
{
    (void)line;
    (void)cookie;
    return ours(bus, dev, fun) ? 0 : ENXIO;
}

/* the interrupt thread: each time the device interrupts, its handler, in
   the rump kernel */
volatile uint64_t rumpcomp_irq_us, rumpcomp_irq_sched_us, rumpcomp_irq_done_us, rumpcomp_irq_unsched_us;   /* (debug: rdusb's RDUSB_LAT) */
static uint64_t host_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

static void *irq_thread(void *unused)
{
    (void)unused;
    int fd = vfiodev_irq(gate, 0);
    if (fd < 0) {
        fprintf(stderr, "%s: the device's interrupt: %s\n", rumphost_who, strerror(errno));
        return 0;
    }
    rumpuser_component_kthread();
    for (;;) {
        uint64_t n;
        if (read(fd, &n, sizeof n) != (ssize_t)sizeof n) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "%s: interrupt: %s\n", rumphost_who, strerror(errno));
            return 0;
        }
        rumpcomp_irq_us = host_us();
        rumpuser_component_schedule(0);
        rumpcomp_irq_sched_us = host_us();
        irq_handler(irq_arg);
        rumpcomp_irq_done_us = host_us();
        rumpuser_component_unschedule();
        rumpcomp_irq_unsched_us = host_us();
        vfiodev_irq_done(gate, 0);
    }
}

void *rumpcomp_pci_irq_establish(unsigned cookie, int (*handler)(void *), void *arg)
{
    (void)cookie;
    if (irq_handler)
        return 0;                       /* (one device, one vector) */
    irq_handler = handler;
    irq_arg = arg;
    pthread_t t;
    if (pthread_create(&t, 0, irq_thread, 0) != 0)
        return 0;
    return (void *)irq_handler;
}

int rumpcomp_pci_dmalloc(size_t size, size_t align, unsigned long *pap, unsigned long *vap)
{
    uint64_t bus;
    void *va = size <= DMA_MAX && align <= DMA_MAX ? vfiodev_dma_alloc(gate, size, align ? align : 8, 0, &bus) : 0;
    if (!va)
        return ENOMEM;
    *pap = (unsigned long)bus;
    *vap = (unsigned long)va;
    return 0;
}

void rumpcomp_pci_dmafree(unsigned long vacookie, size_t size)
{
    vfiodev_dma_free(gate, (void *)vacookie, size);
}

int rumpcomp_pci_dmamem_map(struct rumpcomp_pci_dmaseg *segs, size_t nseg, size_t totlen, void **vap)
{
    (void)totlen;
    if (nseg != 1)
        return EOPNOTSUPP;              /* (every allocation is one piece) */
    *vap = (void *)segs[0].ds_vacookie;
    return 0;
}

unsigned long rumpcomp_pci_virt_to_mach(void *va)
{
    uint64_t bus = vfiodev_dma_bus(gate, va);
    if (!bus)
        fprintf(stderr, "%s: %p is not DMA memory\n", rumphost_who, va);
    return (unsigned long)bus;
}

/* NetBSD's bus_dmatag_subregion (EHCI asks for a tag below 4 GiB for its
   control structures), which rump's bus_dma lacks: not offered, and EHCI
   goes on with the whole tag, as it does where a port has none. (With an
   IOMMU the gate's bus addresses are low anyway: vfiodev's IOVA0 up.) */
int rumpns_bus_dmatag_subregion(void *tag, unsigned long min, unsigned long max, void **newtag, int flags);
int rumpns_bus_dmatag_subregion(void *tag, unsigned long min, unsigned long max, void **newtag, int flags)
{
    (void)tag, (void)min, (void)max, (void)newtag, (void)flags;
    return EOPNOTSUPP;
}

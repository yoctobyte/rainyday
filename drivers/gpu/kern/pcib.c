/* drivers/gpu/kern: the host bridge under FreeBSD's own PCI driver (pci.c,
   unchanged): the device the gate gave this process, at its real address
   (domain, bus, slot, function), and nothing else on the bus. Its
   configuration space is the host side's (VFIO's config region, which
   virtualizes the BARs: their sizing works as on hardware). Memory
   resources come from one rman spanning everything, mapped when activated
   through hc_mapdev (the gate's BAR regions; write-combining when the
   map request asks for it). I/O ports are not mapped: an x86 process has
   no in/out (bochs-display and later cards use memory BARs).

   Interrupts: the gate gives one vector (the host's: MSI, else the INTx
   pin, an eventfd). It is offered both ways, as MSI (one message) and as
   the routed pin (RDPCIB_IRQ), so whichever the driver asks for is that
   one. bus_setup_intr starts an interrupt thread: it waits for the
   eventfd, runs the filter, then the handler, as FreeBSD's ithreads do,
   and tells the host it is handled (a pin is unmasked again).

   bsd_pci_attach (the host side calls it after bsd_init): the bridge put
   under the root bus and probed, which attaches pci, which finds the
   device, which vgapci takes and hands to LinuxKPI's drmn: the driver. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/bus.h>
#include <sys/module.h>
#include <sys/rman.h>
#include <sys/malloc.h>
#include <machine/bus.h>
#include <machine/resource.h>
#include <dev/pci/pcivar.h>
#include <dev/pci/pcireg.h>
#include <dev/pci/pcib_private.h>
#include <sys/kthread.h>
#include <sys/proc.h>
#include <vm/vm.h>
#include "pcib_if.h"
#include "../host/hc.h"
#include "kern.h"

#define RDPCIB_IRQ 16                   /* the pin's number, and the message's (MSI): one vector either way */

struct rdpcib_softc {
    struct rman irq;
    struct rman mem, io, busnum;         /* (busnum: bus numbers, which pci allocates its own from) */
    int domain, bus, slot, func;
};

static int rdpcib_probe(device_t dev)
{
    device_set_desc(dev, "Rainyday gated PCI device");
    return BUS_PROBE_NOWILDCARD;
}

static int rdpcib_attach(device_t dev)
{
    struct rdpcib_softc *sc = device_get_softc(dev);
    hc_pci_loc(&sc->domain, &sc->bus, &sc->slot, &sc->func);
    sc->mem.rm_type = RMAN_ARRAY;
    sc->mem.rm_descr = "gated memory";
    sc->io.rm_type = RMAN_ARRAY;
    sc->io.rm_descr = "gated I/O ports";
    sc->busnum.rm_type = RMAN_ARRAY;
    sc->busnum.rm_descr = "PCI bus numbers";
    sc->irq.rm_type = RMAN_ARRAY;
    sc->irq.rm_descr = "the gated interrupt";
    if (rman_init(&sc->irq) || rman_manage_region(&sc->irq, RDPCIB_IRQ, RDPCIB_IRQ) || rman_init(&sc->mem) || rman_manage_region(&sc->mem, 0, ~(rman_res_t)0) || rman_init(&sc->io) ||
        rman_manage_region(&sc->io, 0, 0xffff) || rman_init(&sc->busnum) || rman_manage_region(&sc->busnum, 0, PCI_BUSMAX))
        return ENXIO;
    device_printf(dev, "%04x:%02x:%02x.%x\n", sc->domain, sc->bus, sc->slot, sc->func);
    device_add_child(dev, "pci", DEVICE_UNIT_ANY);
    bus_attach_children(dev);
    return 0;
}

static int rdpcib_read_ivar(device_t dev, device_t child, int which, uintptr_t *result)
{
    struct rdpcib_softc *sc = device_get_softc(dev);
    (void)child;
    switch (which) {
    case PCIB_IVAR_DOMAIN:
        *result = sc->domain;
        return 0;
    case PCIB_IVAR_BUS:
        *result = sc->bus;
        return 0;
    }
    return ENOENT;
}

static int rdpcib_write_ivar(device_t dev, device_t child, int which, uintptr_t value)
{
    (void)dev; (void)child; (void)which; (void)value;
    return EINVAL;
}

/* ---- configuration space: the one device's (and, read-only, the few on
   its bus the host side was given copies of: hc_pci_ro_read), all ones elsewhere ---- */

static int ours(struct rdpcib_softc *sc, u_int bus, u_int slot, u_int func)
{
    return (int)bus == sc->bus && (int)slot == sc->slot && (int)func == sc->func;
}

static int rdpcib_maxslots(device_t dev) { (void)dev; return PCI_SLOTMAX; }

static uint32_t rdpcib_read_config(device_t dev, u_int bus, u_int slot, u_int func, u_int reg, int width)
{
    struct rdpcib_softc *sc = device_get_softc(dev);
    unsigned v;
    if ((int)bus == sc->bus && !ours(sc, bus, slot, func) && hc_pci_ro_read((int)slot, (int)func, (int)reg, width, &v))
        return v;
    if (!ours(sc, bus, slot, func) || reg + (u_int)width > 4096)
        return width == 1 ? 0xff : width == 2 ? 0xffff : 0xffffffff;
    return hc_pci_cfg_read((int)reg, width);
}

static void rdpcib_write_config(device_t dev, u_int bus, u_int slot, u_int func, u_int reg, uint32_t val, int width)
{
    struct rdpcib_softc *sc = device_get_softc(dev);
    if (ours(sc, bus, slot, func) && reg + (u_int)width <= 4096)
        hc_pci_cfg_write((int)reg, val, width);
}

static int rdpcib_route_interrupt(device_t pcib, device_t dev, int pin)
{
    (void)pcib; (void)dev; (void)pin;
    return hc_pci_irq() ? RDPCIB_IRQ : PCI_INVALID_IRQ;
}

static int rdpcib_alloc_msi(device_t pcib, device_t dev, int count, int maxcount, int *irqs)
{
    (void)pcib; (void)dev; (void)maxcount;
    if (count != 1 || !hc_pci_irq())
        return ENXIO;
    irqs[0] = RDPCIB_IRQ;
    return 0;
}

static int rdpcib_alloc_msix(device_t pcib, device_t dev, int *irq)
{
    (void)pcib; (void)dev; (void)irq;
    return ENXIO;
}

/* (what pci.c writes into the MSI capability: Rainyday's VFIO keeps the
   real one, the kernel's, so any value does) */
static int rdpcib_map_msi(device_t pcib, device_t dev, int irq, uint64_t *addr, uint32_t *data)
{
    (void)pcib; (void)dev;
    *addr = 0xfee00000;
    *data = (uint32_t)irq;
    return 0;
}

static int rdpcib_release_msi(device_t pcib, device_t dev, int count, int *irqs)
{
    (void)pcib; (void)dev; (void)count; (void)irqs;
    return 0;
}

static int rdpcib_release_msix(device_t pcib, device_t dev, int irq)
{
    (void)pcib; (void)dev; (void)irq;
    return ENXIO;
}

/* PCIe features (hot plug, AER, ...): the device's to use as it likes
   (pci_pci.c's pcib_request_feature_allow) */
static int rdpcib_request_feature(device_t pcib, device_t dev, enum pci_feature feature)
{
    (void)pcib; (void)dev; (void)feature;
    return 0;
}

/* ---- resources ---- */

static struct rman *rdpcib_get_rman(device_t dev, int type, u_int flags)
{
    struct rdpcib_softc *sc = device_get_softc(dev);
    (void)flags;
    switch (type) {
    case SYS_RES_MEMORY:
        return &sc->mem;
    case SYS_RES_IOPORT:
        return &sc->io;
    case PCI_RES_BUS:
        return &sc->busnum;
    case SYS_RES_IRQ:
        return &sc->irq;
    }
    return NULL;
}

static struct resource *rdpcib_alloc_resource(device_t dev, device_t child, int type, int rid, rman_res_t start,
                                              rman_res_t end, rman_res_t count, u_int flags)
{
    if (type != SYS_RES_MEMORY && type != SYS_RES_IOPORT && type != PCI_RES_BUS && type != SYS_RES_IRQ)
        return NULL;
    return bus_generic_rman_alloc_resource(dev, child, type, rid, start, end, count, flags);
}

static int rdpcib_map_resource(device_t dev, device_t child, struct resource *r, struct resource_map_request *argsp,
                               struct resource_map *map)
{
    struct resource_map_request args;
    rman_res_t start, length;
    (void)dev; (void)child;
    if (rman_get_type(r) != SYS_RES_MEMORY)
        return EOPNOTSUPP;              /* (I/O ports: no in/out in a process) */
    resource_init_map_request(&args);
    int e = resource_validate_map_request(r, argsp, &args, &start, &length);
    if (e)
        return e;
    void *va = hc_mapdev(start, length, args.memattr == VM_MEMATTR_WRITE_COMBINING);
    if (!va)
        return ENXIO;
    map->r_bustag = X86_BUS_SPACE_MEM;
    map->r_bushandle = (bus_space_handle_t)va;
    map->r_size = length;
    map->r_vaddr = va;
    return 0;
}

static int rdpcib_unmap_resource(device_t dev, device_t child, struct resource *r, struct resource_map *map)
{
    (void)dev; (void)child; (void)r;
    hc_unmapdev(map->r_vaddr, map->r_size);
    return 0;
}

/* ---- the interrupt thread ---- */

struct rdintr {
    driver_filter_t *filter;
    driver_intr_t *handler;
    void *arg;
    volatile int stop, stopped;
    volatile int running;               /* in the filter or the handler now */
    struct thread *td;
};
static struct rdintr *volatile the_intr;    /* (one vector: one handler at a time) */

/* synchronize_irq: until the handler running now (if one is) returns */
void _intr_drain(int irq)
{
    (void)irq;
    struct rdintr *ih = the_intr;
    while (ih && ih->running)
        hc_yield();
}

static void intr_thread(void *a)
{
    struct rdintr *ih = a;
    while (!ih->stop) {
        if (!hc_pci_irq_wait(100))
            continue;
        ih->running = 1;
        int r = ih->filter ? ih->filter(ih->arg) : FILTER_SCHEDULE_THREAD;
        if ((r & FILTER_SCHEDULE_THREAD) && ih->handler)
            ih->handler(ih->arg);
        ih->running = 0;
        hc_pci_irq_done();
    }
    ih->stopped = 1;
    wakeup(ih);
    kthread_exit();
}

static int rdpcib_setup_intr(device_t dev, device_t child, struct resource *irq, int flags, driver_filter_t *filter,
                             driver_intr_t *intr, void *arg, void **cookiep)
{
    (void)dev; (void)irq; (void)flags;
    if (!hc_pci_irq())
        return ENXIO;
    struct rdintr *ih = malloc(sizeof *ih, M_DEVBUF, M_WAITOK | M_ZERO);
    ih->filter = filter;
    ih->handler = intr;
    ih->arg = arg;
    int e = kthread_add(intr_thread, ih, NULL, &ih->td, 0, 0, "irq%d: %s", RDPCIB_IRQ, device_get_nameunit(child));
    if (e) {
        free(ih, M_DEVBUF);
        return e;
    }
    *cookiep = ih;
    the_intr = ih;
    return 0;
}

static int rdpcib_teardown_intr(device_t dev, device_t child, struct resource *irq, void *cookie)
{
    (void)dev; (void)child; (void)irq;
    struct rdintr *ih = cookie;
    if (the_intr == ih)
        the_intr = NULL;
    ih->stop = 1;
    while (!ih->stopped)
        tsleep(ih, 0, "irqstop", hz / 10);
    free(ih, M_DEVBUF);
    return 0;
}

static bus_dma_tag_t rdpcib_get_dma_tag(device_t dev, device_t child)
{
    (void)dev; (void)child;
    return NULL;
}

static device_method_t rdpcib_methods[] = {
    DEVMETHOD(device_probe, rdpcib_probe),
    DEVMETHOD(device_attach, rdpcib_attach),
    DEVMETHOD(device_shutdown, bus_generic_shutdown),

    DEVMETHOD(bus_read_ivar, rdpcib_read_ivar),
    DEVMETHOD(bus_write_ivar, rdpcib_write_ivar),
    DEVMETHOD(bus_get_rman, rdpcib_get_rman),
    DEVMETHOD(bus_alloc_resource, rdpcib_alloc_resource),
    DEVMETHOD(bus_adjust_resource, bus_generic_rman_adjust_resource),
    DEVMETHOD(bus_release_resource, bus_generic_rman_release_resource),
    DEVMETHOD(bus_activate_resource, bus_generic_rman_activate_resource),
    DEVMETHOD(bus_deactivate_resource, bus_generic_rman_deactivate_resource),
    DEVMETHOD(bus_map_resource, rdpcib_map_resource),
    DEVMETHOD(bus_unmap_resource, rdpcib_unmap_resource),
    DEVMETHOD(bus_get_dma_tag, rdpcib_get_dma_tag),
    DEVMETHOD(bus_setup_intr, rdpcib_setup_intr),
    DEVMETHOD(bus_teardown_intr, rdpcib_teardown_intr),

    DEVMETHOD(pcib_maxslots, rdpcib_maxslots),
    DEVMETHOD(pcib_read_config, rdpcib_read_config),
    DEVMETHOD(pcib_write_config, rdpcib_write_config),
    DEVMETHOD(pcib_route_interrupt, rdpcib_route_interrupt),
    DEVMETHOD(pcib_alloc_msi, rdpcib_alloc_msi),
    DEVMETHOD(pcib_release_msi, rdpcib_release_msi),
    DEVMETHOD(pcib_alloc_msix, rdpcib_alloc_msix),
    DEVMETHOD(pcib_release_msix, rdpcib_release_msix),
    DEVMETHOD(pcib_map_msi, rdpcib_map_msi),
    DEVMETHOD(pcib_request_feature, rdpcib_request_feature),
    DEVMETHOD_END
};

/* named pcib, as x86's host bridge (legacy_pcib): pci attaches to that */
DEFINE_CLASS_0(pcib, rdpcib_driver, rdpcib_methods, sizeof(struct rdpcib_softc));
DRIVER_MODULE(rdpcib, root, rdpcib_driver, 0, 0);

/* 0, or ENXIO: no device (*why), or the bridge did not attach */
int bsd_pci_attach(const char **why)
{
    if (!hc_pci_open(why))
        return ENXIO;
    /* the bus passes FreeBSD runs at SI_SUB_CONFIGURE, all at once: the
       drivers (registered at BUS_PASS_DEFAULT) eligible from here on */
    bus_topo_lock();
    if (bus_get_pass() < BUS_PASS_DEFAULT)
        root_bus_configure();
    device_t d = device_add_child(root_bus, "pcib", DEVICE_UNIT_ANY);
    int e = d ? device_probe_and_attach(d) : ENXIO;
    bus_topo_unlock();
    if (e) {
        printf("rdpcib: %s: %d\n", d ? "probe and attach" : "add child", e);
        *why = "the bridge did not attach";
    }
    return e;
}

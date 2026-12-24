/* Rainyday: the device gate for devices of the chip itself (no PCI: a
   Raspberry Pi's USB controller), found in the device tree. Which ones is
   fixed by the architecture (asm/vfio_platform.h): devices the kernel has
   no driver for. Each is a node, /dev/vfio/platform-N, that one process at
   a time has open (include/uapi/rainyday/vfio_platform.h: Linux's
   vfio-platform, but for its groups and containers).

   There is no IOMMU before them: such a device's DMA reaches all memory, so
   its driver is a trusted user: root's node (0600), CAP_SYS_RAWIO to open
   it, and vfio.enable_unsafe_noiommu_mode=0 refuses it altogether (as
   dev/vfio.c does for PCI without an IOMMU).

   These CPUs' caches do not see a device's DMA. So the memory for it is not
   the process's own but the gate's, taken at boot: one contiguous piece a
   device, mapped uncached, that no one else ever gets. A driver killed with
   a transfer under way therefore leaves nothing written to but that piece,
   until the device is stopped a moment later: at boot, at the last close
   and before each open it is reset. The process learns no physical address
   but the piece's. */
#include <stdint.h>
#include <linux/vfio.h>
#include <rainyday/vfio_platform.h>
#include "vfio_platform.h"
#include "asm/vfio_platform.h"
#include "asm/irq.h"
#include "asm/io.h"
#include "asm/clock.h"
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../mm.h"
#include "../errno.h"
#include "../kprintf.h"
#include "../lib/fdt.h"
#include "../lib/string.h"
#include "../uaccess.h"
#include "../arch/common/common.h"

#define NPLAT 4
#define SHIFT 40                        /* a region's offset: its index above this */
#define DMA_SIZE (2ULL << 20)

static const struct { const char *tree, *name; } names[] = { ARCH_VFIO_PLATFORM };

static struct plat {
    char name[24];                      /* its node's */
    const char *kind;                   /* what a driver is told it is */
    uint64_t pa, size;
    uint64_t dma, dma_bus;
    volatile uint8_t *regs;             /* (the kernel's, for its reset) */
    void *dma_k;
    int irq, irq_on;
    int open;
    struct file *trigger;               /* the interrupt's eventfd */
} plats[NPLAT];
static int nplats;
static int allowed = 1;

int vfio_plat_noiommu_param(const char *s)
{
    if (s[0] < '0' || s[0] > '1' || s[1])
        return -1;
    allowed = s[0] == '1';
    return 0;
}

/* ---- stopped, whatever it was doing ---- */

#define DWC2_GAHBCFG  0x08              /* bit 0: interrupts; bit 5: DMA */
#define DWC2_GRSTCTL  0x10
#define DWC2_IDLE     (1u << 31)
#define DWC2_CSFTRST  1u

static int until(volatile uint8_t *r, uint32_t bit, uint32_t is)    /* a few ms at most */
{
    for (uint64_t end = clock_ns() + 5000000; (readl(r) & bit) != is; )
        if (clock_ns() > end)
            return -1;
    return 0;
}

static int reset(struct plat *p)
{
    if (strcmp(p->kind, "brcm,bcm2835-usb") != 0)
        return -ENOTTY;
    writel(0, p->regs + DWC2_GAHBCFG);
    int r = until(p->regs + DWC2_GRSTCTL, DWC2_IDLE, DWC2_IDLE);
    writel(DWC2_CSFTRST, p->regs + DWC2_GRSTCTL);
    if (until(p->regs + DWC2_GRSTCTL, DWC2_CSFTRST, 0) < 0 || until(p->regs + DWC2_GRSTCTL, DWC2_IDLE, DWC2_IDLE) < 0)
        r = -1;
    if (r < 0)
        kprintf("rainyday: vfio: %s does not say it stopped\n", p->name);
    return r < 0 ? -EIO : 0;
}

/* ---- finding them ---- */

/* where a device on node's bus sees pa (its parent's dma-ranges; none: as the CPU does); 0: it does not */
static uint64_t bus_of(int node, uint64_t pa, uint64_t n)
{
    int bus = fdt_parent(node), up = bus >= 0 ? fdt_parent(bus) : -1, len;
    const uint32_t *r = bus >= 0 ? fdt_prop(bus, "dma-ranges", &len) : 0;
    if (!r || !len)
        return pa;
    int ca = (int)fdt_u32(bus, "#address-cells", 2), cs = (int)fdt_u32(bus, "#size-cells", 1),
        cp = up >= 0 ? (int)fdt_u32(up, "#address-cells", 2) : (int)fdt_u32(0, "#address-cells", 2);
    if (ca < 1 || ca > 2 || cs < 1 || cs > 2 || cp < 1 || cp > 2)
        return 0;
    for (; len >= 4 * (ca + cp + cs); len -= 4 * (ca + cp + cs), r += ca + cp + cs) {
        uint64_t child = fdt_cells(r, ca), cpu = fdt_cells(r + ca, cp), size = fdt_cells(r + ca + cp, cs);
        if (pa >= cpu && n <= size && pa - cpu <= size - n)
            return child + (pa - cpu);
    }
    return 0;
}

static void add(int node, const char *kind)
{
    struct plat *p = &plats[nplats];
    int level;
    memset(p, 0, sizeof *p);
    ksnprintf(p->name, sizeof p->name, "platform-%d", nplats);
    p->kind = kind;
    if (fdt_reg(node, 0, &p->pa, &p->size) < 0 || (p->pa | p->size) & (PAGE_SIZE - 1) || !p->size ||
        !(p->regs = ioremap(p->pa, p->size)) || arch_vfio_platform_on(kind) < 0) {
        kprintf("rainyday: vfio: %s: cannot be used\n", fdt_name(node));
        return;                         /* (registers that share a page with others': never handed out) */
    }
    reset(p);
    p->irq = fdt_irq(node, 0, &level);
    p->dma = frames_alloc_contig(DMA_SIZE / PAGE_SIZE, DMA_SIZE);
    if (p->dma) {
        arch_dma_uncached(p->dma, DMA_SIZE);
        p->dma_k = ioremap_wc(p->dma, DMA_SIZE);
        p->dma_bus = bus_of(node, p->dma, DMA_SIZE);
    }
    if (!p->dma_k || !p->dma_bus) {
        kprintf("rainyday: vfio: %s: no memory for its DMA\n", fdt_name(node));
        return;
    }
    nplats++;
    kprintf("rainyday: vfio: /dev/vfio/%s: %s (%s), for a userland driver; no IOMMU: trusted users only (CAP_SYS_RAWIO)%s\n",
            p->name, fdt_name(node), kind, allowed ? "" : "; refused (vfio.enable_unsafe_noiommu_mode=0)");
}

void vfio_plat_init(void)
{
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++)
        for (int node = fdt_find(0, names[i].tree); node >= 0 && nplats < NPLAT; node = fdt_find(node, names[i].tree))
            add(node, names[i].name);
    if (!nplats || !allowed)
        return;
    struct inode *ip, *dev = mount_devroot();
    if (fs_lookup(fs_ipath(dev), "vfio", &ip) < 0)
        fs_create(fs_ipath(dev), "vfio", S_IFDIR | 0755, &ip);
    for (int i = 0; i < nplats; i++) {
        char path[40];
        ksnprintf(path, sizeof path, "vfio/%s", plats[i].name);
        fs_mknod(fs_ipath(dev), path, S_IFCHR | 0600, DEV(VFIO_GROUP_MAJOR, VFIO_PLAT_MINOR + i));
    }
}

/* ---- the interrupt: a line of its own, masked as it fires ---- */

static void fire(void *arg)
{
    struct plat *p = arg;
    irq_mask(p->irq);
    if (p->trigger)
        eventfd_signal(p->trigger);
}

static void irq_off(struct plat *p)
{
    if (p->irq_on)
        irq_unregister_arg(p->irq, fire, p);
    p->irq_on = 0;
    if (p->trigger)
        file_close(p->trigger);
    p->trigger = 0;
}

static long set_irqs(struct plat *p, unsigned long arg)
{
    struct vfio_irq_set h;
    int32_t fd = -1;
    if (copy_from_user(&h, arg, sizeof h))
        return -EFAULT;
    if (h.argsz < sizeof h || h.index != 0 || h.start != 0 || p->irq <= 0)
        return -EINVAL;
    switch (h.flags) {
    case VFIO_IRQ_SET_DATA_NONE | VFIO_IRQ_SET_ACTION_MASK:
    case VFIO_IRQ_SET_DATA_NONE | VFIO_IRQ_SET_ACTION_UNMASK:
        if (h.count != 1 || !p->irq_on)
            return -EINVAL;
        if (h.flags & VFIO_IRQ_SET_ACTION_MASK)
            irq_mask(p->irq);
        else
            irq_unmask(p->irq);
        return 0;
    case VFIO_IRQ_SET_DATA_NONE | VFIO_IRQ_SET_ACTION_TRIGGER:
        if (h.count == 0)
            irq_off(p);
        else if (h.count == 1 && p->trigger)
            eventfd_signal(p->trigger); /* (as if it had come: a test) */
        else
            return -EINVAL;
        return 0;
    case VFIO_IRQ_SET_DATA_EVENTFD | VFIO_IRQ_SET_ACTION_TRIGGER:
        break;
    default:
        return -EINVAL;
    }
    if (h.count != 1 || h.argsz < sizeof h + 4 || copy_from_user(&fd, arg + sizeof h, 4))
        return -EINVAL;
    if (fd < 0) {
        irq_off(p);
        return 0;
    }
    struct file *ev = fd_get(fd);
    if (!ev || ev->kind != FILE_EVENTFD)
        return -EINVAL;
    ev = file_dup(ev);
    irq_off(p);
    p->trigger = ev;
    if (irq_register_arg(p->irq, fire, p) < 0) {
        irq_off(p);
        return -ENOSPC;
    }
    p->irq_on = 1;
    return 0;
}

/* ---- its file ---- */

int vfio_plat_open(uint32_t rdev, struct file **out, int flags)
{
    int i = (int)(rdev & 0xFF) - VFIO_PLAT_MINOR;
    if (i < 0 || i >= nplats || !allowed)
        return -ENODEV;
    struct plat *p = &plats[i];
    if (!capable(CAP_SYS_RAWIO))
        return -EPERM;
    if (p->open)
        return -EBUSY;
    struct file *f = file_new(FILE_VFIO_PLAT, flags);
    if (!f)
        return -ENOMEM;
    p->open = 1;
    f->priv = p;
    reset(p);                           /* (first, so that nothing writes there still) */
    memset(p->dma_k, 0, DMA_SIZE);
    *out = f;
    return 0;
}

/* (its mappings hold the file: this comes after the last of them) */
void vfio_plat_close(struct file *f)
{
    struct plat *p = f->priv;
    irq_off(p);
    reset(p);
    p->open = 0;
}

static uint64_t region(const struct plat *p, uint64_t i, uint64_t *size)
{
    *size = i == RAINYDAY_VFIO_PLATFORM_REGS ? p->size : i == RAINYDAY_VFIO_PLATFORM_DMA ? DMA_SIZE : 0;
    return i == RAINYDAY_VFIO_PLATFORM_REGS ? p->pa : p->dma;
}

long vfio_plat_mmap(struct file *f, uint64_t len, int prot, uint64_t off)
{
    uint64_t size, pa = region(f->priv, off >> SHIFT, &size), o = off & ((1ULL << SHIFT) - 1);
    if (o & (PAGE_SIZE - 1) || !len || o >= size || PAGE_ROUND_UP(len) > size - o || prot & PROT_EXEC)
        return -EINVAL;
    return uvm_map_device(current, len, prot, pa + o, off >> SHIFT == RAINYDAY_VFIO_PLATFORM_DMA, f);
}

long vfio_plat_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    struct plat *p = f->priv;
    switch (req) {
    case VFIO_DEVICE_GET_INFO: {
        uint32_t min = IOCTL_MINSZ(struct vfio_device_info, num_irqs);
        struct vfio_device_info u;
        if (copy_from_user(&u, arg, min))
            return -EFAULT;
        if (u.argsz < min)
            return -EINVAL;
        u.flags = VFIO_DEVICE_FLAGS_PLATFORM | VFIO_DEVICE_FLAGS_RESET;
        u.num_regions = 2;
        u.num_irqs = p->irq > 0;
        return copy_to_user(arg, &u, min);
    }
    case VFIO_DEVICE_GET_REGION_INFO: {
        uint32_t min = IOCTL_MINSZ(struct vfio_region_info, offset);
        struct vfio_region_info u;
        uint64_t size;
        if (copy_from_user(&u, arg, min))
            return -EFAULT;
        if (u.argsz < min || u.index > RAINYDAY_VFIO_PLATFORM_DMA)
            return -EINVAL;
        region(p, u.index, &size);
        u.size = size;
        u.offset = (uint64_t)u.index << SHIFT;
        u.cap_offset = 0;
        u.flags = VFIO_REGION_INFO_FLAG_MMAP;   /* (mapped only: no read or write calls) */
        return copy_to_user(arg, &u, min);
    }
    case VFIO_DEVICE_GET_IRQ_INFO: {
        uint32_t min = IOCTL_MINSZ(struct vfio_irq_info, count);
        struct vfio_irq_info u;
        if (copy_from_user(&u, arg, min))
            return -EFAULT;
        if (u.argsz < min || u.index != 0 || p->irq <= 0)
            return -EINVAL;
        u.count = 1;
        u.flags = VFIO_IRQ_INFO_EVENTFD | VFIO_IRQ_INFO_MASKABLE | VFIO_IRQ_INFO_AUTOMASKED;
        return copy_to_user(arg, &u, min);
    }
    case VFIO_DEVICE_SET_IRQS:
        return set_irqs(p, arg);
    case VFIO_DEVICE_RESET:
        return reset(p);
    case RAINYDAY_VFIO_PLATFORM_INFO: {
        struct rainyday_vfio_platform u;
        memset(&u, 0, sizeof u);
        u.dma_bus = p->dma_bus;
        u.dma_size = DMA_SIZE;
        ksnprintf(u.compatible, sizeof u.compatible, "%s", p->kind);
        return copy_to_user(arg, &u, sizeof u) ? -EFAULT : 0;
    }
    }
    return -ENOTTY;
}

/* Rainyday: the device gate. A PCI device kept from the kernel's drivers
   (vfio-pci.ids= on the command line) is handed to a process through
   Linux's VFIO interface, so a driver written for Linux's vfio-pci runs
   unchanged:

     /dev/vfio/vfio          a container (VFIO_GET_API_VERSION,
                             VFIO_CHECK_EXTENSION, VFIO_SET_IOMMU)
     /dev/vfio/noiommu-N     one group per device; VFIO_GROUP_SET_CONTAINER,
                             VFIO_GROUP_GET_DEVICE_FD
     the device's file       its regions (BARs, configuration space) read
                             and written at index << 40, BARs mapped;
                             MSI and MSI-X delivered to eventfds
                             (VFIO_DEVICE_SET_IRQS); VFIO_DEVICE_RESET

   With an IOMMU (iommu.h) the groups are /dev/vfio/N (N: its isolation
   group, dev/pci.c, as /sys/kernel/iommu_groups) and a container is
   Linux's type1: a domain of its own, VFIO_IOMMU_MAP_DMA mapping the
   owner's pages (held while mapped) at the addresses it chooses; a gated
   device reaches nothing else, and nothing at all before it is owned.
   Its interrupts are confined only with interrupt remapping as well
   (every I/O APIC known to it): without that a device raises any vector,
   and its driver needs CAP_SYS_RAWIO as below. The MSI-X table and PBA are
   the kernel's: pread/pwrite skip them (mmap does not; with remapping a
   write there reaches only the device's own entries, as Linux allows).
   Without one this is Linux's no-IOMMU mode: the device can DMA anywhere, so opening a group needs
   CAP_SYS_RAWIO (a trusted driver user) and the kernel says so at boot;
   vfio.enable_unsafe_noiommu_mode=0 refuses it altogether. The driver
   finds DMA addresses for its MAP_HUGETLB memory in /proc/self/pagemap.
   Who may open a group is up to its node's owner and mode (root, 0600:
   an admin hands it to a driver user with chown). On release the device's
   interrupts go, its bus mastering and decoding stop, and it is reset
   (FLR) when it can be. A USB host controller (xHCI, EHCI, OHCI, UHCI)
   is first stopped by its own run bit, when it is kept at boot and again
   on release: with no reset to stop it, one left running walks schedules
   in memory that is no longer its driver's (the firmware's at boot, a
   killed driver's freed pages after), and bus mastering off alone does
   not stop every one (QEMU's EHCI goes on writing). A line interrupt (INTx) is masked when it comes,
   as on Linux, and the driver unmasks it (VFIO_IRQ_SET_ACTION_UNMASK).
   A memory BAR is offered only where nothing else is: not over memory in
   the boot map (RAM, ACPI, reserved: PCIe configuration space), the CPU's
   own window (0xFEC00000-0xFEFFFFFF: APICs, the interrupt window), or
   another device's BAR; and mmap'able only where its pages hold nothing
   else (a BAR smaller than a page shares one). The owner's configuration
   space is the device's but for what places it and what reaches past it
   (0035): the BARs and ROM are virtual, MSI and MSI-X the kernel's, the
   command register's INTx disable virtual (the kernel masks the line),
   the power state virtual (the device stays in D0), and an FLR asked for
   there is the kernel's reset, which puts the BARs back. A bridge is
   refused. Pages mapped for DMA are pinned (frame_pin): copy on write and
   fork leave the device the process's page (0056). */
#include <stdint.h>
#include <linux/vfio.h>                 /* (include/uapi: shared with the drivers) */
#include <rainyday/vfio_wc.h>
#include <rainyday/vfio_pm.h>
#include "vfio.h"
#include "../acpi/acpi.h"
#include "pci.h"
#include "iommu.h"
#include "asm/pci.h"
#include "asm/irq.h"
#include "asm/io.h"
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../mm.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../uaccess.h"
#include "../multiboot.h"
#include "../console.h"
#include "fb.h"

#define NGATE   16                      /* devices (a PC: 7 USB controllers, a NIC, a GPU, ...) */
#define MAXVEC  32                      /* interrupts a device may ask for */

#define TYPE1_TYPE   VFIO_TYPE1_IOMMU
#define TYPE1V2_TYPE VFIO_TYPE1v2_IOMMU
#define NOIOMMU_TYPE VFIO_NOIOMMU_IOMMU
#define IDX_BAR5   VFIO_PCI_BAR5_REGION_INDEX
#define IDX_ROM    VFIO_PCI_ROM_REGION_INDEX
#define IDX_CONFIG VFIO_PCI_CONFIG_REGION_INDEX
#define IDX_VGA    VFIO_PCI_VGA_REGION_INDEX
#define NREGIONS   VFIO_PCI_NUM_REGIONS
#define IDX_OPREGION NREGIONS           /* Intel graphics: the first device-specific region (its OpRegion) */
#define IRQ_INTX VFIO_PCI_INTX_IRQ_INDEX
#define IRQ_MSI  VFIO_PCI_MSI_IRQ_INDEX
#define IRQ_MSIX VFIO_PCI_MSIX_IRQ_INDEX
#define NIRQS    VFIO_PCI_NUM_IRQS
#define SHIFT 40                        /* VFIO_PCI_OFFSET_SHIFT */
#define PCI_BAR_PREFETCH 8              /* a memory BAR's prefetchable bit */

struct gate;

struct vslot {                          /* one interrupt: a vector and its eventfd */
    struct gate *g;
    int vec;
    struct file *trigger;
};

/* Device Control's fields the owner sees but does not set (Linux's
   vfio-pci virtualises them): Max Payload Size (a size the path does not
   take breaks traffic for others), Max Read Request Size (host-wide),
   Phantom Functions (requester ids the IOMMU does not expect) */
#define DEVCTL_KEPT ((7u << 5) | (1u << 9) | (7u << 12))

struct gate {
    struct pci_dev pci;
    int num;
    char name[16];                      /* "0000:00:04.0" */
    uint64_t bar_pa[6], bar_size[6];
    /* the BAR registers its owner sees, as Linux's vfio-pci virtualises
       them: what was last written, within what the BAR decodes, with its
       type bits; so sizing one (all ones written, then read) works, and
       the device itself stays where the kernel put it */
    uint32_t vbar[6], vbar_mask[6], vbar_flags[6];
    volatile uint8_t *hc_regs;          /* (a USB host controller's, for quiesce) */
    int bar_io[6];
    int bar_mmap[6];                    /* mmap offered: page-aligned, alone in its pages (0034) */
    volatile uint8_t *bar_k[6];         /* the kernel's mapping, made when first used */
    int msi_cap, msix_cap, msix_n;      /* (msix_n 0: no MSI-X offered; its registers still kept) */
    int pm_cap, exp_cap, af_cap;        /* power management, PCI Express, Advanced Features (0035) */
    uint32_t vintx_off;                 /* the command register's INTx disable as the owner set it */
    uint32_t vpower;                    /* the power state the owner asked for (the device stays in D0) */
    uint16_t devctl_k;                  /* Device Control's MPS, MRRS, phantom functions as the kernel found them */
    uint16_t vdevctl;                   /* those as the owner wrote them (virtual, as vfio-pci's) */
    int msix_bar;                       /* the BAR the table and the PBA are in */
    uint64_t msix_lo[2], msix_hi[2];    /* the table and the PBA in it: the kernel's (0033) */
    volatile uint8_t *msix_tbl;
    int group_open, dev_open;
    int touched;                        /* a driver opened the device (its state may be the driver's now) */
    int gone;                           /* given back (vfio_unbind): no gate until bound again */
    uint16_t cmd0;                      /* the command register as the kernel found it */
    uint8_t *opregion;                  /* Intel graphics: its OpRegion's copy (opregion_find), opregion_len */
    uint32_t opregion_len;
    int opregion_tried;
    uint32_t asls;                      /* config 0xFC as firmware left it (Intel: the OpRegion's address) */
    int vga_ok;                         /* it decodes legacy VGA: its ports given (vga_rw) */
    uint8_t *rom;                       /* its ROM's copy (rom_find), rom_len bytes; rom_tried: looked */
    uint32_t rom_len;
    int rom_tried;
    struct file *container;             /* its group's container (held) */
    int irq_index;                      /* -1, IRQ_MSI or IRQ_MSIX */
    struct vslot slot[MAXVEC];
    /* system sleep (rainyday/vfio_pm.h): the driver's eventfd (0: it does
       not handle sleep), what was last asked of it and its number, the
       number it last answered; held: asleep, its bus mastering off (cmd:
       the command register to put back) */
    struct file *pm_ev;
    uint32_t pm_event, pm_flags;
    uint64_t pm_seq, pm_ack;
    int pm_held;
    uint16_t pm_cmd;
};

struct vcont {
    int type;                           /* 0 until VFIO_SET_IOMMU */
    int groups;
    struct iommu_domain *dom;           /* with an IOMMU: what its devices may reach */
    struct { uint64_t base, limit; } idmap[8];  /* its devices' RMRRs, mapped identity (rmrr_map) */
    int nidmap;
};

static struct gate gates[NGATE];
static int ngates;
static int vga_decoder(const struct gate *g);    /* (the legacy VGA ports: below) */
static int noiommu_ok = 1;              /* vfio.enable_unsafe_noiommu_mode= */
static int mmu;                         /* an IOMMU confines the devices (type1) */

/* a device is confined to its driver: its DMA by the IOMMU, its interrupt
   messages by remapping (which checks who sent each). Without remapping a
   device raises any vector it likes (an MSI-X entry, or a DMA write to the
   interrupt window), so its driver must be trusted: CAP_SYS_RAWIO, as
   without an IOMMU (Linux: allow_unsafe_interrupts=0). The design, every
   state explored: docs/assurance/gate-model.py. The device must also be
   alone in its isolation group (dev/pci.c, ticket 0036): one behind a
   bridge that aliases it, or one that can reach its peers without ACS,
   is as unconfined as without an IOMMU. */
static int alone(const struct gate *g)
{
    int grp = pci_group(&g->pci);       /* (-1: hot-added, in no group: never alone; all such
                                           were counted together as one, the second audit) */
    return grp >= 0 && pci_group_size(grp) == 1;
}

static int isolated(const struct gate *g)
{
    return mmu && iommu_irq_remapped() && alone(g);
}

int vfio_noiommu_param(const char *s)
{
    if ((s[0] != '0' && s[0] != '1') || s[1])
        return -1;
    noiommu_ok = s[0] == '1';
    return 0;
}

static const char hexd[] = "0123456789abcdef";

static void gate_name(struct gate *g)
{
    char *s = g->name;
    memcpy(s, "0000:", 5);
    s[5] = hexd[g->pci.bus >> 4];
    s[6] = hexd[g->pci.bus & 15];
    s[7] = ':';
    s[8] = hexd[g->pci.dev >> 4];
    s[9] = hexd[g->pci.dev & 15];
    s[10] = '.';
    s[11] = hexd[g->pci.fn & 7];
    s[12] = 0;
}

static void quiesce(struct gate *g);

/* the device's MSI-X table and PBA, as it says: offered only when each
   lies within a memory BAR (a device saying otherwise would have the
   kernel write wherever it pointed) */
static void msix_check(struct gate *g)
{
    int n = (int)(pci_read32(&g->pci, (uint8_t)g->msix_cap) >> 16 & 0x7FF) + 1;
    uint32_t tbl = pci_read32(&g->pci, (uint8_t)(g->msix_cap + 4));
    uint32_t pba = pci_read32(&g->pci, (uint8_t)(g->msix_cap + 8));
    int bir = (int)(tbl & 7);
    uint64_t t = tbl & ~7u, p = pba & ~7u, tn = (uint64_t)n * 16, pn = ((uint64_t)n + 63) / 64 * 8;
    if (bir > 5 || (int)(pba & 7) != bir || g->bar_io[bir] || !g->bar_pa[bir] ||
        t + tn > g->bar_size[bir] || p + pn > g->bar_size[bir]) {
        kprintf("rainyday: vfio: %s: its MSI-X table is not within a BAR: MSI-X not offered\n", g->name);
        return;
    }
    g->msix_n = n;
    g->msix_bar = bir;
    g->msix_lo[0] = t;
    g->msix_hi[0] = t + tn;
    g->msix_lo[1] = p;
    g->msix_hi[1] = p + pn;
}

/* ---- where a BAR may be (ticket 0034) ---- */

static int overlaps(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen)
{
    return a < b + blen && b < a + alen;
}

/* [pa, pa + len) clashes with memory, the CPU's own window, or a BAR of
   any PCI function but (self, bar): its other BARs' bases are read from
   configuration space (sizing a device in use would move it), the gate's
   own with their sizes */
static int clash(uint64_t pa, uint64_t len, const struct gate *self, int bar)
{
    if (!pa || pa + len < pa || pa < 0x100000)
        return 1;                       /* (nothing, wrapping, or the first MiB: firmware's) */
    for (int i = 0; i < boot.nmmap; i++)    /* RAM, ACPI, reserved (configuration space: ECAM) */
        if (overlaps(pa, len, boot.mmap[i].addr, boot.mmap[i].len))
            return 1;
#ifdef __x86_64__
    if (overlaps(pa, len, 0xFEC00000u, 0x400000u))
        return 1;                       /* I/O APICs, HPET, the IOMMU, local APICs, the interrupt window */
#endif
    struct pci_dev d;
    for (int n = 0; pci_nth(n, &d) == 0; n++) {
        int same = self && d.bus == self->pci.bus && d.dev == self->pci.dev && d.fn == self->pci.fn;
        int nbars = (pci_read32(&d, 0x0C) >> 16 & 0x7F) == 1 ? 2 : 6;   /* (a bridge: two) */
        for (int j = 0; j < nbars; j++) {
            uint32_t raw = pci_bar(&d, j);
            if (raw & 1)
                continue;
            uint64_t base = pci_bar_addr(&d, j);
            int wide = (raw & 6) == 4;
            if (!(same && j == bar) && base) {
                uint64_t size = 1;      /* (its base, at least) */
                for (int k = 0; k < ngates; k++)
                    if (gates[k].pci.bus == d.bus && gates[k].pci.dev == d.dev && gates[k].pci.fn == d.fn)
                        size = gates[k].bar_size[j] ? gates[k].bar_size[j] : 1;
                if (same)
                    size = self->bar_size[j] ? self->bar_size[j] : 1;
                if (overlaps(pa, len, base, size))
                    return 1;
            }
            if (wide)
                j++;
        }
    }
    return 0;
}

/* vfio.check_bar=ADDR,...: a test of the placement rule (QEMU's firmware
   never puts a BAR over RAM). Each address (hex; "bar": the first gated
   device's BAR 0, as if another device's) is judged as a page-sized BAR
   and the verdict logged; nothing is ever mapped there. */
#define NCHECK 8
static uint64_t check_at[NCHECK];
static int ncheck;

int vfio_check_bar_param(const char *s)
{
    while (*s && ncheck < NCHECK) {
        uint64_t v = 0;
        if (s[0] == 'b' && s[1] == 'a' && s[2] == 'r') {
            v = ~0ULL;
            s += 3;
        } else {
            if (s[0] == '0' && s[1] == 'x')
                s += 2;
            for (; *s && *s != ','; s++) {
                int c = *s, x = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
                if (x < 0)
                    return -1;
                v = v << 4 | (uint64_t)x;
            }
        }
        if (*s && *s != ',')
            return -1;
        check_at[ncheck++] = v;
        if (*s)
            s++;
    }
    return 0;
}

static void check_bars(void)
{
    for (int i = 0; i < ncheck; i++) {
        uint64_t pa = check_at[i] == ~0ULL ? (ngates ? gates[0].bar_pa[0] : 0) : check_at[i];
        kprintf("rainyday: vfio: check_bar %p: %s\n", (void *)pa,
                clash(pa, PAGE_SIZE, 0, -1) ? "refused" : "allowed");
    }
}

/* an I/O BAR: ports no system device has (below 0x1000: the PICs, the
   timer, the keyboard, CMOS, serial, PCI configuration at 0xCF8) and no
   other function's I/O BAR (their bases; the gate's with sizes). Trusted
   as reported, port 0xCF8 gave a driver every device's configuration
   (the second audit's gate M5) */
static int io_clash(uint64_t base, uint64_t size, const struct gate *self, int bar)
{
    if (base < 0x1000 || base + size > 0x10000 || base + size < base)
        return 1;
    struct pci_dev d;
    for (int n = 0; pci_nth(n, &d) == 0; n++) {
        int same = self && d.bus == self->pci.bus && d.dev == self->pci.dev && d.fn == self->pci.fn;
        int nbars = (pci_read32(&d, 0x0C) >> 16 & 0x7F) == 1 ? 2 : 6;
        for (int j = 0; j < nbars; j++) {
            uint32_t raw = pci_bar(&d, j);
            if (!(raw & 1)) {
                if ((raw & 6) == 4)
                    j++;
                continue;
            }
            if (same && j == bar)
                continue;
            uint64_t b = raw & 0xFFFCu, sz = 1;
            for (int k = 0; k < ngates; k++)
                if (gates[k].pci.bus == d.bus && gates[k].pci.dev == d.dev && gates[k].pci.fn == d.fn &&
                    gates[k].bar_size[j])
                    sz = gates[k].bar_size[j];
            if (b && overlaps(base, size, b, sz))
                return 1;
        }
    }
    return 0;
}

/* each memory BAR placed where only it is, or not offered; mmap only where
   its pages hold nothing else (a BAR smaller than a page shares one) */
static void bars_check(struct gate *g)
{
    for (int i = 0; i < 6; i++) {
        if (g->bar_size[i] && g->bar_io[i] && io_clash(g->bar_pa[i], g->bar_size[i], g, i)) {
            kprintf("rainyday: vfio: %s: I/O BAR %d at %#lx (%lu ports) is not where a device may be: not offered\n",
                    g->name, i, (unsigned long)g->bar_pa[i], (unsigned long)g->bar_size[i]);
            g->bar_size[i] = 0;
            g->bar_pa[i] = 0;
            continue;
        }
        if (!g->bar_size[i] || g->bar_io[i])
            continue;
        uint64_t pa = g->bar_pa[i], size = g->bar_size[i];
        if (clash(pa, size, g, i)) {
            kprintf("rainyday: vfio: %s: BAR %d at %p (%lu bytes) is not where a device may be: not offered\n",
                    g->name, i, (void *)pa, (unsigned long)size);
            g->bar_size[i] = 0;
            g->bar_pa[i] = 0;
            continue;
        }
        uint64_t lo = PAGE_ROUND_DOWN(pa), hi = PAGE_ROUND_UP(pa + size);
        g->bar_mmap[i] = !(pa & (PAGE_SIZE - 1)) && (hi - lo == size || !clash(lo, hi - lo, g, i));
    }
}

/* the virtual BARs as the device's are (each new owner starts there) */
static void vbar_reset(struct gate *g)
{
    for (int i = 0; i < 6; i++)
        g->vbar[i] = g->vbar_mask[i] ? pci_read32(&g->pci, (uint8_t)(0x10 + 4 * i)) : 0;
}

/* a device kept for the gate: its BARs, interrupts, and quiet until owned.
   A bridge is not: its windows and its secondary bus reset reach the
   devices behind it, which are not its owner's (0035) */
static int gate_add(const struct pci_dev *dp)
{
    struct pci_dev d = *dp;
    if (pci_read32(&d, 0x0C) >> 16 & 0x7F) {
        kprintf("rainyday: vfio: %02x:%02x.%x (%04x:%04x) is not a device's header (a bridge): refused\n",
                d.bus, d.dev, d.fn, d.vendor, d.device);
        return -EINVAL;
    }
    if (iommu_present() && !iommu_covers(&d)) {
        kprintf("rainyday: vfio: %02x:%02x.%x (%04x:%04x) does not go through the IOMMU: refused\n",
                d.bus, d.dev, d.fn, d.vendor, d.device);
        return -EINVAL;
    }
    uint32_t cls = pci_read32(&d, 0x08) >> 16;     /* (class, subclass) */
    if ((cls >> 8) == 0x06 || cls == 0x0806) {
        /* the chipset's: host and ISA/LPC bridges (the firmware's flash,
           legacy I/O behind them), the IOMMU: never a driver process's
           (a root-made bind took them: the second audit's low list) */
        kprintf("rainyday: vfio: %02x:%02x.%x (%04x:%04x) is the chipset's (class %04x): refused\n",
                d.bus, d.dev, d.fn, d.vendor, d.device, cls);
        return -EINVAL;
    }
    {
        int n = ngates;                 /* (a device given back and bound again: its old place) */
        for (int k = 0; k < ngates; k++)
            if (gates[k].gone && gates[k].pci.bus == d.bus && gates[k].pci.dev == d.dev && gates[k].pci.fn == d.fn)
                n = k;
        struct gate *g = &gates[n];
        if (n < ngates && g->rom)       /* (bound again: its ROM looked up again) */
            kfree(g->rom);
        memset(g, 0, sizeof *g);
        g->pci = d;
        g->num = n;
        if (n == ngates)
            ngates++;
        g->cmd0 = (uint16_t)pci_read32(&d, 0x04);
        g->asls = d.vendor == 0x8086 ? pci_read32(&d, 0xFC) : 0;   /* (firmware's, before a driver writes it) */
        g->vga_ok = vga_decoder(g);
        g->irq_index = -1;
        gate_name(g);
        for (int i = 0; i < 6; i++) {
            uint32_t bar = pci_bar(&d, i);
            g->bar_size[i] = pci_bar_size(&d, i);
            if (!g->bar_size[i])
                continue;
            g->bar_io[i] = bar & 1;
            g->bar_pa[i] = g->bar_io[i] ? (bar & ~3u) : pci_bar_addr(&d, i);
            if (!g->bar_io[i] && (bar & 6) == 4)
                i++;                    /* (its upper half) */
        }
        bars_check(g);
        for (int i = 0; i < 6; i++) {
            uint32_t bar = pci_bar(&d, i);
            if (!g->bar_size[i])
                continue;
            if (g->bar_io[i]) {
                g->vbar_mask[i] = (uint32_t)~(g->bar_size[i] - 1) & ~3u;
                g->vbar_flags[i] = 1;
            } else {
                g->vbar_mask[i] = (uint32_t)~(g->bar_size[i] - 1) & ~0xFu;
                g->vbar_flags[i] = bar & 0xF;
                if ((bar & 6) == 4 && i < 5) {          /* its upper half */
                    g->vbar_mask[i + 1] = (uint32_t)(~(g->bar_size[i] - 1) >> 32);
                    i++;
                }
            }
        }
        vbar_reset(g);
        for (int i = 0; i < 6; i++)     /* the screen there (a GPU's VRAM): the driver's now */
            if (g->bar_size[i] && !g->bar_io[i]) {
                screen_gated(g->bar_pa[i], g->bar_size[i]);
                fb_gated(g->bar_pa[i], g->bar_size[i]);
            }
        g->msi_cap = pci_cap(&d, 0x05);
        g->msix_cap = pci_cap(&d, 0x11);
        if (g->msix_cap)
            msix_check(g);
        g->pm_cap = pci_cap(&d, 0x01);
        g->exp_cap = pci_cap(&d, 0x10);
        g->af_cap = pci_cap(&d, 0x13);
        if (g->exp_cap)
            g->vdevctl = g->devctl_k = (uint16_t)(pci_read32(&d, (uint8_t)(g->exp_cap + 8)) & DEVCTL_KEPT);
        /* quiet until someone owns it (a USB controller the firmware left running: stopped) */
        quiesce(g);
        pci_write32(&d, 0x04, (pci_read32(&d, 0x04) & 0xFFFF & ~7u) | (1u << 10));
        kprintf("rainyday: vfio: %s (%04x:%04x) kept for a userland driver%s\n", g->name, d.vendor, d.device,
                isolated(g) ? "; the IOMMU confines its DMA and interrupts" :
                mmu && !alone(g) ? "; its isolation group holds other devices: trusted users only (CAP_SYS_RAWIO)" :
                mmu ? "; the IOMMU confines its DMA, not its interrupts (no remapping): trusted users only (CAP_SYS_RAWIO)" :
                noiommu_ok ? "; no IOMMU: trusted users only (CAP_SYS_RAWIO), its DMA reaches all memory"
                           : "; no IOMMU and vfio.enable_unsafe_noiommu_mode=0: refused");
    }
    return 0;
}

void vfio_init(void)
{
    struct pci_dev d;
    mmu = iommu_present();
    for (int n = 0; ngates < NGATE && pci_find_reserved(n, &d) == 0; n++)
        gate_add(&d);
    check_bars();
}

/* /dev/vfio and /dev/vfio/vfio (once), and gate i's group: /dev/vfio/N,
   N its isolation group as in /sys/kernel/iommu_groups (a second gated
   device in one group, trusted users only: N-i), or noiommu-i */
static void make_node(int i)
{
    struct inode *ip, *dev = mount_devroot();
    if (fs_lookup(fs_ipath(dev), "vfio", &ip) < 0) {
        fs_create(fs_ipath(dev), "vfio", S_IFDIR | 0755, &ip);
        fs_mknod(fs_ipath(dev), "vfio/vfio", S_IFCHR | 0666, DEV_VFIO);
    }
    if (!mmu && !noiommu_ok)
        return;
    char path[32];
    int grp = pci_group(&gates[i].pci);
    if (!mmu)
        ksnprintf(path, sizeof path, "vfio/noiommu-%d", i);
    else
        ksnprintf(path, sizeof path, "vfio/%d", grp >= 0 ? grp : i);
    if (fs_mknod(fs_ipath(dev), path, S_IFCHR | 0600, DEV(VFIO_GROUP_MAJOR, i)) == -EEXIST) {
        ksnprintf(path, sizeof path, "vfio/%d-%d", grp, i);
        fs_mknod(fs_ipath(dev), path, S_IFCHR | 0600, DEV(VFIO_GROUP_MAJOR, i));
    }
}

void vfio_make_nodes(void)
{
    for (int i = 0; i < ngates; i++)
        make_node(i);
}

/* a device given to the gate after boot (sysfs: driver_override
   "vfio-pci", then drivers_probe or vfio-pci's bind), as Linux binds
   vfio-pci: only one no driver holds */
int vfio_bind(const struct pci_dev *d)
{
    if (pci_driver(d))
        return -EBUSY;
    int again = -1;
    for (int k = 0; k < ngates; k++)
        if (gates[k].gone && gates[k].pci.bus == d->bus && gates[k].pci.dev == d->dev && gates[k].pci.fn == d->fn)
            again = k;
    if (again < 0 && ngates == NGATE)
        return -ENOSPC;
    if (gate_add(d) < 0)
        return -EINVAL;
    iommu_detach(d);                    /* its DMA blocked until owned, as a device kept at boot */
    pci_claim(d, "vfio-pci");
    if (again < 0)                      /* (one bound again has its node) */
        make_node(ngates - 1);
    return 0;
}

/* a gated device nobody holds given back (sysfs: vfio-pci's unbind, as
   Linux unbinds it; rainyday-gpud's way back when a display driver gave
   up). No kernel driver takes it after boot: it stays driverless. One no
   driver ever opened is as the kernel found it: its command register
   (decoding, DMA), its DMA untranslated again, and the loader's screen
   and /dev/fb0 back if they were in it. One a driver had: reset when it
   closed (release), its DMA blocked and kept off (what the driver left
   running there is not the kernel's), its memory decoded again so the
   screen, if still showing the loader's buffer, can come back. */
/* a gated device a driver process has open */
int vfio_busy(const struct pci_dev *d)
{
    for (int i = 0; i < NGATE; i++)
        if (gates[i].dev_open && !gates[i].gone && gates[i].pci.bus == d->bus && gates[i].pci.dev == d->dev &&
            gates[i].pci.fn == d->fn)
            return 1;
    return 0;
}

/* ---- system sleep: the driver processes asked (rainyday/vfio_pm.h) ---- */

static int pm_chan;                     /* (an answer, or a device closed) */
static uint32_t pm_timeout_ms = 20000;

uint32_t vfio_pm_timeout(void) { return pm_timeout_ms; }
void vfio_pm_set_timeout(uint32_t ms) { pm_timeout_ms = ms; }

static int pm_open(const struct gate *g)
{
    return g->dev_open && !g->gone;
}

static void pm_tell(struct gate *g, uint32_t event, uint32_t flags)
{
    g->pm_event = event;
    g->pm_flags = flags;
    g->pm_seq++;
    if (g->pm_ev)
        eventfd_signal(g->pm_ev);
}

/* every driver of an open gated device told the machine is going to
   sleep, and waited for (each its device left quiet); 0, or -EBUSY with
   the suspend called off (those told, told again: RESUME, not slept) */
int vfio_pm_suspend(void)
{
    for (int i = 0; i < ngates; i++)
        if (pm_open(&gates[i]) && !gates[i].pm_ev) {
            kprintf("rainyday: suspend: %s is open by a driver process that does not handle sleep "
                    "(RAINYDAY_VFIO_PM_SET)\n", gates[i].name);
            return -EBUSY;
        }
    for (int i = 0; i < ngates; i++)
        if (pm_open(&gates[i]))
            pm_tell(&gates[i], RAINYDAY_VFIO_PM_SUSPEND, 0);
    uint64_t until = ticks + (uint64_t)pm_timeout_ms * HZ / 1000 + 1;
    long r = 0;
    for (;;) {
        int waiting = 0;
        for (int i = 0; i < ngates; i++)
            waiting += pm_open(&gates[i]) && gates[i].pm_event == RAINYDAY_VFIO_PM_SUSPEND &&
                       gates[i].pm_ack != gates[i].pm_seq;
        if (!waiting)
            break;
        if (ticks >= until) {
            r = -EBUSY;
            break;
        }
        if (sleep_until(&pm_chan, until) < 0) {
            r = -EINTR;
            break;
        }
    }
    for (int i = 0; i < ngates; i++) {
        struct gate *g = &gates[i];
        if (!pm_open(g) || g->pm_event != RAINYDAY_VFIO_PM_SUSPEND)
            continue;
        if (r < 0) {
            if (g->pm_ack != g->pm_seq)
                kprintf("rainyday: suspend: %s's driver did not leave it quiet in %u ms: not suspending\n",
                        g->name, pm_timeout_ms);
            continue;
        }
        g->pm_cmd = (uint16_t)pci_read32(&g->pci, 0x04);    /* (no DMA while it is held) */
        pci_write32(&g->pci, 0x04, g->pm_cmd & ~4u);
        g->pm_held = 1;
    }
    if (r < 0)
        vfio_pm_resume(0);
    return (int)r;
}

/* the machine woke (slept) or the suspend was called off: each driver told
   its device is its own again */
static void reset(struct gate *g);

/* After S3 a device that slept comes back from power-on, reset, as SLEPT
   tells its driver. After a hibernation the machine booted afresh first,
   and the firmware may have used it (SeaBIOS starts an NVMe controller to
   look for a disk): what the driver left quiet is reset here, so SLEPT
   holds (a device without a function-level reset stays as it is). */
void vfio_pm_reset_slept(void)
{
    for (int i = 0; i < ngates; i++) {
        struct gate *g = &gates[i];
        if (pm_open(g) && g->pm_event == RAINYDAY_VFIO_PM_SUSPEND) {
            reset(g);
            pci_resume_dev(&g->pci);    /* (its configuration as at suspend: MSI, MSI-X, as S3's wake gives it) */
        }
    }
}

void vfio_pm_resume(int slept)
{
    for (int i = 0; i < ngates; i++) {
        struct gate *g = &gates[i];
        if (g->pm_held) {
            pci_write32(&g->pci, 0x04, g->pm_cmd);
            g->pm_held = 0;
        }
        if (pm_open(g) && g->pm_event == RAINYDAY_VFIO_PM_SUSPEND)
            pm_tell(g, RAINYDAY_VFIO_PM_RESUME, slept ? RAINYDAY_VFIO_PM_SLEPT : 0);
    }
}

static long pm_ioctl(struct gate *g, uint64_t req, unsigned long arg)
{
    struct rainyday_vfio_pm p;
    if (copy_from_user(&p, arg, sizeof p))
        return -EFAULT;
    if (p.argsz < sizeof p)
        return -EINVAL;
    if (req == RAINYDAY_VFIO_PM_SET) {
        struct file *ev = 0;
        if (p.eventfd >= 0) {
            struct file *f = fd_get(p.eventfd);
            if (!f || f->kind != FILE_EVENTFD)
                return -EINVAL;
            ev = file_dup(f);
        }
        if (g->pm_ev)
            file_close(g->pm_ev);
        g->pm_ev = ev;
        return 0;
    }
    if (req == RAINYDAY_VFIO_PM_GET) {
        p.event = g->pm_event;
        p.flags = g->pm_flags;
        p.seq = g->pm_seq;
        p.eventfd = -1;
        return copy_to_user(arg, &p, sizeof p);
    }
    if (p.seq != g->pm_seq || g->pm_event == RAINYDAY_VFIO_PM_NONE)
        return -ESTALE;                 /* (not what is asked now) */
    g->pm_ack = p.seq;
    if (g->pm_event == RAINYDAY_VFIO_PM_RESUME)
        g->pm_event = RAINYDAY_VFIO_PM_NONE;
    wakeup(&pm_chan);
    return 0;
}

int vfio_unbind(const struct pci_dev *d)
{
    struct gate *g = 0;
    for (int k = 0; k < ngates; k++)
        if (!gates[k].gone && gates[k].pci.bus == d->bus && gates[k].pci.dev == d->dev && gates[k].pci.fn == d->fn)
            g = &gates[k];
    if (!g)
        return -ENODEV;
    if (g->group_open || g->dev_open)   /* (its driver's device file outlives the group's) */
        return -EBUSY;
    if (!g->touched) {
        pci_write32(&g->pci, 0x04, g->cmd0);
        iommu_pass(&g->pci);
    } else {
        pci_write32(&g->pci, 0x04, (uint32_t)(g->cmd0 & ~4u) | (1u << 10));
    }
    g->gone = 1;
    pci_claim(&g->pci, 0);
    for (int i = 0; i < 6; i++)
        if (g->bar_size[i] && !g->bar_io[i]) {
            fb_ungated(g->bar_pa[i], g->bar_size[i]);
            screen_ungated(g->bar_pa[i], g->bar_size[i]);
        }
    kprintf("rainyday: vfio: %s given back%s\n", g->name,
            g->touched ? " (a driver had it: reset, its DMA kept off)" : " (no driver had it: as it was)");
    return 0;
}

/* ---- interrupts ---- */

static void vslot_fire(void *arg)
{
    struct vslot *s = arg;
    if (s->trigger)
        eventfd_signal(s->trigger);
}

static volatile uint8_t *msix_entry(struct gate *g, int i)
{
    return g->msix_tbl + 16 * i;
}

static void slot_release(struct gate *g, int i)
{
    struct vslot *s = &g->slot[i];
    if (g->irq_index == IRQ_MSIX && g->msix_tbl && i < g->msix_n)
        writel(1, msix_entry(g, i) + 12);       /* masked (only the table's own entries: past
                                                   them is another mapping, the second audit) */
    if (s->vec)
        msi_free(s->vec);
    s->vec = 0;
    if (s->trigger)
        file_close(s->trigger);
    s->trigger = 0;
}

/* INTx, a shared line: if it is this device asserting it, its line is
   masked (until the driver unmasks it) and its eventfd raised */
static void intx_fire(void *arg)
{
    struct gate *g = arg;
    uint32_t cs = pci_read32(&g->pci, 0x04);
    if (!(cs >> 16 & 0x08) || (cs & (1u << 10)))   /* (not asserting, or masked already) */
        return;
    pci_write32(&g->pci, 0x04, (cs & 0xFFFF) | (1u << 10));
    if (g->slot[0].trigger)
        eventfd_signal(g->slot[0].trigger);
}

static void intx_mask(struct gate *g, int masked)
{
    uint32_t cmd = pci_read32(&g->pci, 0x04) & 0xFFFF;
    pci_write32(&g->pci, 0x04, masked ? cmd | (1u << 10) : cmd & ~(1u << 10));
}

#ifndef PCI_LINES                       /* (asm/pci.h: the line register's numbers, where they are not the PICs') */
#define PCI_LINES 16
#endif

/* the device's INTx line: ACPI's GSI for its pin, else the line the
   firmware wrote (an ISA line) */
static uint32_t intx_gsi(struct gate *g)
{
    uint32_t gsi;
    uint8_t pin = (uint8_t)(pci_read32(&g->pci, 0x3C) >> 8);
    if (acpi_pci_gsi(g->pci.bus, g->pci.dev, pin, &gsi) == 0)
        return gsi;
    return g->pci.irq && g->pci.irq < PCI_LINES ? g->pci.irq : 0;
}

static void irqs_off(struct gate *g)
{
    if (g->irq_index < 0)
        return;
    if (g->irq_index == IRQ_INTX) {
        irq_unregister_pci(intx_gsi(g), intx_fire, g);
        intx_mask(g, 1);
        slot_release(g, 0);
        g->irq_index = -1;
        return;
    }
    for (int i = 0; i < MAXVEC; i++)
        slot_release(g, i);
    if (g->irq_index == IRQ_MSIX) {
        uint32_t ctl = pci_read32(&g->pci, (uint8_t)g->msix_cap);
        pci_write32(&g->pci, (uint8_t)g->msix_cap, ctl & ~(1u << 31));
    } else {
        uint32_t ctl = pci_read32(&g->pci, (uint8_t)g->msi_cap);
        pci_write32(&g->pci, (uint8_t)g->msi_cap, ctl & ~(1u << 16));
    }
    g->irq_index = -1;
}

static int irqs_on(struct gate *g, int index)
{
    if (index == IRQ_MSIX) {
        if (!g->msix_n)
            return -EINVAL;
        if (!g->msix_tbl) {
            g->msix_tbl = ioremap(g->bar_pa[g->msix_bar] + g->msix_lo[0], (uint64_t)g->msix_n * 16);
            if (!g->msix_tbl)
                return -ENOMEM;
        }
        uint32_t ctl = pci_read32(&g->pci, (uint8_t)g->msix_cap);
        pci_write32(&g->pci, (uint8_t)g->msix_cap, ctl | (1u << 30));      /* all masked meanwhile */
        for (int i = 0; i < g->msix_n; i++)
            writel(1, msix_entry(g, i) + 12);
        pci_write32(&g->pci, (uint8_t)g->msix_cap, (ctl | (1u << 31)) & ~(1u << 30));
    }
    uint32_t cmd = pci_read32(&g->pci, 0x04);
    pci_write32(&g->pci, 0x04, (cmd & 0xFFFF) | (1u << 10));             /* its line: off */
    g->irq_index = index;
    return 0;
}

/* vector i to the eventfd file (held by the caller, now the slot's) */
static int slot_set(struct gate *g, int i, struct file *ev)
{
    struct vslot *s = &g->slot[i];
    slot_release(g, i);
    s->g = g;
    s->trigger = ev;
    s->vec = msi_alloc_arg(vslot_fire, s);
    if (s->vec < 0) {
        s->vec = 0;
        slot_release(g, i);
        return -ENOSPC;
    }
    uint64_t ma;
    uint32_t md;
    pci_msi_message(&g->pci, s->vec, &ma, &md);
    if (g->irq_index == IRQ_MSIX) {
        volatile uint8_t *e = msix_entry(g, i);
        writel((uint32_t)ma, e);
        writel((uint32_t)(ma >> 32), e + 4);
        writel(md, e + 8);
        writel(0, e + 12);                      /* unmasked */
    } else {
        uint8_t cap = (uint8_t)g->msi_cap;
        uint32_t ctl = pci_read32(&g->pci, cap);
        pci_write32(&g->pci, (uint8_t)(cap + 4), (uint32_t)ma);
        if ((ctl >> 16) & 0x80) {
            pci_write32(&g->pci, (uint8_t)(cap + 8), (uint32_t)(ma >> 32));
            pci_write32(&g->pci, (uint8_t)(cap + 12), md);
        } else {
            pci_write32(&g->pci, (uint8_t)(cap + 8), md);
        }
        pci_write32(&g->pci, cap, (ctl & ~(0x70u << 16)) | (1u << 16));     /* on, one message */
    }
    return 0;
}

/* a machine whose interrupt controller takes no messages (a PLIC alone): its
   devices' MSI and MSI-X are not offered, so that an owner takes the line */
static void no_message(void *arg) { (void)arg; }
static int messages_work(void)
{
    static int yes;
    if (!yes) {
        int vec = msi_alloc_arg(no_message, 0);
        if (vec >= 0) {
            msi_free(vec);
            yes = 1;
        }
    }
    return yes;
}

static int irq_count(struct gate *g, int index)
{
    if (index == IRQ_INTX)                      /* a pin, and a line the firmware gave it */
        return (pci_read32(&g->pci, 0x3C) >> 8 & 0xFF) && intx_gsi(g) ? 1 : 0;
    if (index == IRQ_MSI)
        return g->msi_cap && messages_work() ? 1 : 0;
    if (index == IRQ_MSIX)              /* (0: no MSI-X, or one not within its BAR) */
        return !messages_work() ? 0 : g->msix_n < MAXVEC ? g->msix_n : MAXVEC;
    return 0;                           /* ERR, REQ: not offered */
}

#define SET_DATA_NONE      VFIO_IRQ_SET_DATA_NONE
#define SET_DATA_BOOL      VFIO_IRQ_SET_DATA_BOOL
#define SET_DATA_EVENTFD   VFIO_IRQ_SET_DATA_EVENTFD
#define SET_ACTION_MASK    VFIO_IRQ_SET_ACTION_MASK
#define SET_ACTION_UNMASK  VFIO_IRQ_SET_ACTION_UNMASK
#define SET_ACTION_TRIGGER VFIO_IRQ_SET_ACTION_TRIGGER

static long set_irqs(struct gate *g, unsigned long arg)
{
    /* the header and its data each copied in once, where they used to be
       checked; the gate's state looked at again after a copy (it may sleep) */
    struct vfio_irq_set h;
    if (copy_from_user(&h, arg, sizeof h))
        return -EFAULT;
    uint32_t data = h.flags & VFIO_IRQ_SET_DATA_TYPE_MASK, action = h.flags & VFIO_IRQ_SET_ACTION_TYPE_MASK;
    if (h.argsz < sizeof h || (data & (data - 1)) || !data || (action & (action - 1)) || !action)
        return -EINVAL;
    int max = irq_count(g, (int)h.index);
    if (!max)
        return -EINVAL;
    if (action != SET_ACTION_TRIGGER) {         /* masking: INTx's only */
        if (h.index != IRQ_INTX || g->irq_index != IRQ_INTX || h.start != 0 || h.count != 1 || data == SET_DATA_EVENTFD)
            return -EINVAL;
        if (data == SET_DATA_BOOL) {
            uint8_t on;
            if (h.argsz < sizeof h + 1 || copy_from_user(&on, arg + sizeof h, 1))
                return -EINVAL;
            if (g->irq_index != IRQ_INTX)
                return -EINVAL;
            if (!on)
                return 0;
        }
        intx_mask(g, action == SET_ACTION_MASK);
        return 0;
    }
    if (data == SET_DATA_NONE && h.count == 0) {        /* off */
        if (g->irq_index == (int)h.index)
            irqs_off(g);
        return 0;
    }
    if (h.start >= (uint32_t)max || h.count > (uint32_t)max - h.start)
        return -EINVAL;
    if (data != SET_DATA_EVENTFD) {     /* fire them, as the device would (a test) */
        uint8_t b[MAXVEC];              /* (count <= max <= MAXVEC) */
        if (data == SET_DATA_BOOL && (h.argsz < sizeof h + h.count || copy_from_user(b, arg + sizeof h, h.count)))
            return -EINVAL;
        if (g->irq_index != (int)h.index)
            return -EINVAL;
        for (uint32_t i = 0; i < h.count; i++)
            if ((data == SET_DATA_NONE || b[i]) && g->slot[h.start + i].trigger)
                eventfd_signal(g->slot[h.start + i].trigger);
        return 0;
    }
    int32_t fds[MAXVEC];                /* (read once: checked, then used) */
    if (h.count == 0 || (h.index == IRQ_INTX && (h.start != 0 || h.count != 1)))
        return -EINVAL;                 /* (none read: fds[0] was used unset, the second audit's
                                           gate H2; the line: one, at 0, as Linux) */
    if (h.argsz < sizeof h + 4 * h.count || copy_from_user(fds, arg + sizeof h, 4 * (uint64_t)h.count))
        return -EINVAL;
    if (g->irq_index >= 0 && g->irq_index != (int)h.index)
        return -EINVAL;                 /* (the other kind is on: off first) */
    for (uint32_t i = 0; i < h.count; i++)
        if (fds[i] >= 0) {
            struct file *f = fd_get(fds[i]);
            if (!f || f->kind != FILE_EVENTFD)
                return -EINVAL;
        }
    if (h.index == IRQ_INTX) {                  /* the line: one eventfd, or none */
        if (fds[0] < 0) {
            irqs_off(g);
            return 0;
        }
        struct file *ev = file_dup(fd_get(fds[0]));
        if (g->irq_index == IRQ_INTX) {
            slot_release(g, 0);
            g->slot[0].trigger = ev;
            return 0;
        }
        g->slot[0].g = g;
        g->slot[0].trigger = ev;
        if (irq_register_pci(intx_gsi(g), 0, intx_fire, g) < 0) {
            slot_release(g, 0);
            return -ENOSPC;
        }
        g->irq_index = IRQ_INTX;
        intx_mask(g, 0);
        return 0;
    }
    if (g->irq_index < 0) {
        long r = irqs_on(g, (int)h.index);
        if (r < 0)
            return r;
    }
    for (uint32_t i = 0; i < h.count; i++) {
        if (fds[i] < 0) {
            slot_release(g, (int)(h.start + i));
            continue;
        }
        long r = slot_set(g, (int)(h.start + i), file_dup(fd_get(fds[i])));
        if (r < 0)
            return r;
    }
    return 0;
}

/* ---- the device's file ---- */

/* a USB host controller stopped by its run bit, waited for (a few ms at
   most) to say it has halted; anything else left as it is */
static void quiesce(struct gate *g)
{
    uint32_t class = pci_read32(&g->pci, 0x08) >> 8;
    if (class != 0x0C0330 && class != 0x0C0320 && class != 0x0C0310 && class != 0x0C0300)
        return;
    uint32_t cmd = pci_read32(&g->pci, 0x04) & 0xFFFF;
    if (class == 0x0C0300) {                    /* UHCI: I/O ports (BAR 4); USBCMD, USBSTS.HCHalted */
        if (!g->bar_io[4] || !g->bar_pa[4] || g->bar_pa[4] > 0xFFFF)
            return;
        uint16_t port = (uint16_t)g->bar_pa[4];
        pci_write32(&g->pci, 0x04, cmd | 1);
        outw(port, (uint16_t)(inw(port) & ~1u));
        for (int i = 0; i < 200000 && !(inw((uint16_t)(port + 2)) & 0x20); i++)
            ;
        pci_write32(&g->pci, 0x04, cmd);
        return;
    }
    if (g->bar_io[0] || !g->bar_pa[0] || g->bar_size[0] < 0x100)
        return;
    if (!g->hc_regs)
        g->hc_regs = ioremap(g->bar_pa[0], 0x1000);
    volatile uint8_t *r = g->hc_regs;
    if (!r)
        return;
    pci_write32(&g->pci, 0x04, cmd | 2);
    if (class == 0x0C0310) {                    /* OHCI: HcControl's functional state to reset */
        writel(0, r + 0x04);
    } else {                                    /* xHCI, EHCI: USBCMD after the capability registers */
        volatile uint8_t *op = r + (readl(r) & 0xFF);
        uint32_t halted = class == 0x0C0330 ? 1u : 1u << 12;
        writel(readl(op) & ~1u, op);
        for (int i = 0; i < 200000 && !(readl(op + 4) & halted); i++)
            ;
    }
    pci_write32(&g->pci, 0x04, cmd);
}

/* the device has a function-level reset (PCI Express's) */
static int can_flr(struct gate *g)
{
    return g->exp_cap && (pci_read32(&g->pci, (uint8_t)(g->exp_cap + 4)) & (1u << 28));
}

/* a function-level reset; it clears the configuration space, so what
   places the device (its BARs, its line) is put back afterwards, as Linux
   does */
static void reset(struct gate *g)
{
    uint32_t saved[16];
    for (int i = 0; i < 16; i++)
        saved[i] = pci_read32(&g->pci, (uint8_t)(4 * i));
    if (pci_flr(&g->pci) < 0)
        return;
    g->vpower = 0;
    uint64_t until = ticks + HZ / 10 + 1;
    static int chan;
    while (ticks < until)               /* (signals or not: a process exiting may hold one) */
        sleep_nointr_until(&chan, until);
    for (int i = 4; i < 16; i++)        /* BARs, ROM, interrupt line (not ids or status) */
        if (i != 10 && i != 11 && i != 13 && i != 14)
            pci_write32(&g->pci, (uint8_t)(4 * i), saved[i]);
    pci_write32(&g->pci, 0x0C, saved[3]);    /* cache line size, latency timer */
    if (g->exp_cap) {                   /* (the payload sizes as they were: the reset's are 128 bytes, 512) */
        uint32_t dc = pci_read32(&g->pci, (uint8_t)(g->exp_cap + 8)) & 0xFFFF;
        pci_write32(&g->pci, (uint8_t)(g->exp_cap + 8), (dc & ~DEVCTL_KEPT) | g->devctl_k);
    }
    g->vdevctl = g->devctl_k;
    pci_write32(&g->pci, 0x04, (saved[1] & 0xFFFF & ~7u) | (1u << 10));  /* quiet, until its owner says */
}

static void unset_container(struct gate *g);

static void release(struct gate *g)
{
    quiesce(g);
    irqs_off(g);
    uint32_t cmd = pci_read32(&g->pci, 0x04);
    pci_write32(&g->pci, 0x04, ((cmd & 0xFFFF) & ~7u) | (1u << 10));       /* no DMA, no decoding */
    reset(g);
    pci_write32(&g->pci, 0x04, ((pci_read32(&g->pci, 0x04) & 0xFFFF) & ~7u) | (1u << 10));
}

/* ---- the ROM (a video BIOS: the VFIO ROM region, read only) ----
   Where the firmware left one, as Linux finds it: ACPI's VFCT (UEFI
   machines put their AMD cards' VBIOS there; the ROM BAR may be gone),
   the device's ROM BAR (when the firmware gave it an address), or, for
   the boot display, the legacy shadow at 0xC0000 (a BIOS boot). Each
   image checked: 0x55AA, a PCI data structure with the device's vendor. */
const void *acpi_find_table(const char sig[4], int nth);

#define ROM_MAX (1u << 20)

static int rom_ok(const struct gate *g, const uint8_t *r, uint32_t len)
{
    if (len < 0x20 || r[0] != 0x55 || r[1] != 0xAA)
        return 0;
    uint32_t pcir = r[0x18] | (uint32_t)r[0x19] << 8;
    if (pcir + 8 > len || memcmp(r + pcir, "PCIR", 4) != 0)
        return 0;
    return (r[pcir + 4] | (uint32_t)r[pcir + 5] << 8) == g->pci.vendor;
}

static int rom_keep(struct gate *g, const uint8_t *src, uint32_t len, const char *from)
{
    if (len > ROM_MAX)
        len = ROM_MAX;
    if (!rom_ok(g, src, len) || !(g->rom = kmalloc(len)))
        return 0;
    memcpy(g->rom, src, len);
    g->rom_len = len;
    kprintf("rainyday: vfio: %s: its ROM (%u KiB) from %s\n", g->name, len >> 10, from);
    return 1;
}

static int rom_vfct(struct gate *g)
{
    const uint8_t *t = acpi_find_table("VFCT", 0);
    if (!t)
        return 0;
    uint32_t tlen = *(const uint32_t *)(t + 4);
    if (tlen < 56)
        return 0;
    uint64_t off = *(const uint32_t *)(t + 52);   /* (64 bits: the firmware's offset plus 28 wrapped
                                                     at 32, read outside the table: the second audit) */
    if (off < 56)
        return 0;                       /* (into the header) */
    while (off + 28 <= tlen) {          /* each: bus, device, function, ids, revision, length; the image */
        const uint8_t *h = t + off;
        uint64_t ilen = *(const uint32_t *)(h + 24);
        if (ilen > tlen - off - 28)
            return 0;
        if (*(const uint32_t *)h == g->pci.bus && *(const uint32_t *)(h + 4) == g->pci.dev &&
            *(const uint32_t *)(h + 8) == g->pci.fn && *(const uint16_t *)(h + 12) == g->pci.vendor &&
            *(const uint16_t *)(h + 14) == g->pci.device)
            return rom_keep(g, h + 28, (uint32_t)ilen, "ACPI's VFCT");
        off += 28 + ilen;
    }
    return 0;
}

static int rom_bar(struct gate *g)
{
    uint32_t was = pci_read32(&g->pci, 0x30), cmd = pci_read32(&g->pci, 0x04) & 0xFFFF;
    uint32_t addr = was & 0xFFFFF800u;
    if (!addr)
        return 0;
    pci_write32(&g->pci, 0x30, 0xFFFFF800u);
    uint32_t size = ~(pci_read32(&g->pci, 0x30) & 0xFFFFF800u) + 1;
    pci_write32(&g->pci, 0x30, was);
    if (size < 2048 || size > (16u << 20))
        return 0;
    if (size > ROM_MAX)
        size = ROM_MAX;
    if (clash(addr, size, g, -1))
        return 0;                       /* (where the device says: not RAM, not another's: a ROM
                                           BAR over RAM had the kernel copy that RAM to the
                                           driver, the second audit) */
    const uint8_t *m = ioremap(addr, size);
    int ok = 0;
    if (m) {
        pci_write32(&g->pci, 0x04, cmd | 2);            /* memory decode, while it is read */
        pci_write32(&g->pci, 0x30, addr | 1);
        uint8_t *tmp = kmalloc(size);
        if (tmp) {
            for (uint32_t i = 0; i < size; i += 4)
                *(uint32_t *)(tmp + i) = *(const volatile uint32_t *)(m + i);
            ok = rom_keep(g, tmp, size, "its ROM BAR");
            kfree(tmp);
        }
        pci_write32(&g->pci, 0x30, was);
        pci_write32(&g->pci, 0x04, cmd);
    }
    return ok;
}

static int rom_shadow(struct gate *g)
{
    int shown = 0;                      /* the boot display: the loader's screen in one of its BARs */
    for (int i = 0; i < 6; i++)
        if (g->bar_size[i] && !g->bar_io[i] && boot.fb_addr >= g->bar_pa[i] &&
            boot.fb_addr < g->bar_pa[i] + g->bar_size[i])
            shown = 1;
    if (!shown)
        return 0;
    const uint8_t *r = P2V(0xC0000);
    return rom_keep(g, r, r[2] ? (uint32_t)r[2] * 512 : 0, "the legacy shadow (0xC0000)");
}

static void rom_find(struct gate *g)
{
    if (g->rom_tried)
        return;
    g->rom_tried = 1;
    if ((pci_read32(&g->pci, 0x08) >> 24) != 0x03)    /* (display controllers' only) */
        return;
    if (!rom_vfct(g) && !rom_bar(g) && !rom_shadow(g))
        kprintf("rainyday: vfio: %s: no ROM found (no VFCT entry, no ROM BAR address, not the boot display)\n",
                g->name);
}

static int bar_index(struct gate *g, int i)
{
    return i >= 0 && i <= IDX_BAR5 && g->bar_size[i];
}

/* byte o of BAR i is in the MSI-X table or its PBA (the kernel programs
   those, from VFIO_DEVICE_SET_IRQS; ticket 0033) */
static int msix_part(struct gate *g, int i, uint64_t o)
{
    if (!g->msix_n || i != g->msix_bar)
        return 0;
    for (int k = 0; k < 2; k++)
        if (o >= g->msix_lo[k] && o < g->msix_hi[k])
            return 1;
    return 0;
}

/* a BAR's registers: the widest aligned access each step, as the
   caller's pread/pwrite asks */
static long bar_rw(struct gate *g, int i, uint64_t o, uint8_t *buf, uint64_t n, int write)
{
    if (o >= g->bar_size[i])
        return 0;
    if (n > g->bar_size[i] - o)
        n = g->bar_size[i] - o;
    if (!g->bar_io[i] && !g->bar_k[i] && !(g->bar_k[i] = ioremap(g->bar_pa[i], g->bar_size[i])))
        return -ENOMEM;
    uint64_t done = 0;
    while (done < n) {
        uint64_t at = o + done, left = n - done;
        int w = (at % 4 == 0 && left >= 4) ? 4 : (at % 2 == 0 && left >= 2) ? 2 : 1;
        if (msix_part(g, i, at)) {      /* the kernel's: reads all ones, writes dropped (as Linux) */
            if (!write)
                buf[done] = 0xFF;
            done++;
            continue;
        }
        if (g->bar_io[i]) {
            uint16_t port = (uint16_t)(g->bar_pa[i] + at);
            if (write) {
                if (w == 4) { uint32_t v; memcpy(&v, buf + done, 4); outl(port, v); }
                else if (w == 2) { uint16_t v; memcpy(&v, buf + done, 2); outw(port, v); }
                else outb(port, buf[done]);
            } else {
                if (w == 4) { uint32_t v = inl(port); memcpy(buf + done, &v, 4); }
                else if (w == 2) { uint16_t v = inw(port); memcpy(buf + done, &v, 2); }
                else buf[done] = inb(port);
            }
        } else {
            volatile uint8_t *a = g->bar_k[i] + at;
            if (write) {
                if (w == 4) { uint32_t v; memcpy(&v, buf + done, 4); writel(v, a); }
                else if (w == 2) { uint16_t v; memcpy(&v, buf + done, 2); writew(v, a); }
                else writeb(buf[done], a);
            } else {
                if (w == 4) { uint32_t v = readl(a); memcpy(buf + done, &v, 4); }
                else if (w == 2) { uint16_t v = readw(a); memcpy(buf + done, &v, 2); }
                else buf[done] = readb(a);
            }
        }
        done += (uint64_t)w;
    }
    return (long)done;
}

/* a configuration-space write the kernel keeps for itself: the BARs and
   ROM address (where the device sits), MSI/MSI-X (VFIO_DEVICE_SET_IRQS
   sets those), and Advanced Features' control (its FLR: see owner_flr) */
static int kept(struct gate *g, uint32_t at)
{
    if ((at >= 0x10 && at < 0x28) || (at >= 0x30 && at < 0x34))
        return 1;
    if (g->msi_cap && at >= (uint32_t)g->msi_cap && at < (uint32_t)g->msi_cap + 24)
        return 1;
    if (g->msix_cap && at >= (uint32_t)g->msix_cap && at < (uint32_t)g->msix_cap + 12)
        return 1;
    if (g->af_cap && at >= (uint32_t)g->af_cap && at < (uint32_t)g->af_cap + 6)
        return 1;
    return 0;
}

/* a reset the owner asked for through configuration space (Device
   Control's or Advanced Features' Initiate FLR): the kernel's, which puts
   back where the device sits; its interrupts go, as VFIO_DEVICE_RESET's */
static void owner_flr(struct gate *g)
{
    if (!can_flr(g))
        return;
    irqs_off(g);
    reset(g);
}

/* the owner's view of the registers the kernel keeps (0035): the command
   register's INTx disable is the kernel's (it masks the line; cleared by
   the owner, a shared line would storm), and the power state is D0 for
   good (from D3hot a device may come back reset, its BARs at 0) */
static uint32_t virt_read(struct gate *g, uint32_t at4, uint32_t word)
{
    if (at4 == 0x04)
        word = (word & ~(1u << 10)) | g->vintx_off;
    if (g->pm_cap && at4 == (uint32_t)g->pm_cap + 4)
        word = (word & ~3u) | g->vpower;
    if (g->exp_cap && at4 == (uint32_t)g->exp_cap + 8)
        word = (word & ~DEVCTL_KEPT) | g->vdevctl;
    return word;
}

static long config_rw(struct gate *g, uint64_t o, uint8_t *buf, uint64_t n, int write)
{
    if (o >= 256)
        return 0;
    if (n > 256 - o)
        n = 256 - o;
    for (uint64_t k = 0; k < n; k++) {
        uint32_t at = (uint32_t)(o + k);
        int sh = (int)(at & 3) * 8;
        if (at >= 0x10 && at < 0x28) {          /* the virtual BARs */
            int b = (int)(at - 0x10) / 4;
            if (!write) {
                buf[k] = (uint8_t)(g->vbar[b] >> sh);
            } else {
                uint32_t v = (g->vbar[b] & ~(0xFFu << sh)) | (uint32_t)buf[k] << sh;
                g->vbar[b] = (v & g->vbar_mask[b]) | g->vbar_flags[b];
            }
            continue;
        }
        if (at >= 0x30 && at < 0x34) {          /* the ROM: none offered */
            if (!write)
                buf[k] = 0;
            continue;
        }
        uint32_t at4 = at & ~3u, word = pci_read32(&g->pci, (uint8_t)at4);
        if (!write) {
            buf[k] = (uint8_t)(virt_read(g, at4, word) >> sh);
            continue;
        }
        if (kept(g, at)) {
            if (g->af_cap && at == (uint32_t)g->af_cap + 4 && (buf[k] & 1))
                owner_flr(g);           /* (Advanced Features' control: Initiate FLR) */
            continue;
        }
        uint32_t phys = word;
        word = (word & ~(0xFFu << sh)) | (uint32_t)buf[k] << sh;
        if (at4 == 0x04) {              /* (status bits are cleared by writing 1: not by us) */
            pci_write32(&g->pci, 0x04, (word & 0xFFFF & ~(1u << 10)) | (phys & (1u << 10)));
            uint32_t want = (uint32_t)(buf[k] & 4) << 8;
            if (at == 0x05 && want != g->vintx_off) {
                /* with the line on, the owner's mask (as vfio-pci: the
                   line's handler masks it again when it comes) */
                if (g->irq_index == IRQ_INTX)
                    intx_mask(g, want != 0);
                g->vintx_off = want;
            }
            continue;
        }
        if (g->pm_cap && at4 == (uint32_t)g->pm_cap + 4) {
            if (sh == 0)
                g->vpower = buf[k] & 3;
            word = (word & ~3u) | (phys & 3);   /* (D0 stays) */
            if (sh != 8)
                word &= ~(1u << 15);    /* (PME status: cleared by writing 1, only when written) */
        }
        if (g->exp_cap && at4 == (uint32_t)g->exp_cap + 8) {
            word &= 0xFFFF;             /* (Device Status: cleared by writing 1: not by us) */
            g->vdevctl = (uint16_t)((g->vdevctl & ~(0xFFu << sh)) | (((uint32_t)buf[k] << sh) & DEVCTL_KEPT));
            word = (word & ~DEVCTL_KEPT) | (phys & DEVCTL_KEPT);
            if (word & (1u << 15)) {
                pci_write32(&g->pci, (uint8_t)at4, word & ~(1u << 15));
                owner_flr(g);
                continue;
            }
        }
        pci_write32(&g->pci, (uint8_t)at4, word);
    }
    return (long)n;
}

/* ---- Intel graphics' OpRegion ----
   What i915 reads at boot from the address in config 0xFC (ASLS): ACPI's
   mailboxes and the video BIOS tables (VBT), which say how the panel and
   the ports are wired. As Linux's vfio_pci_igd.c gives it: a read-only,
   device-specific region (VFIO_REGION_SUBTYPE_INTEL_IGD_OPREGION), a copy
   made at first use; an extended VBT (version 2.0: RVDA absolute, 2.1+:
   relative) put right after the 8 KiB, said as version 2.1 with RVDA 8 KiB.
   The address must be firmware's (inside a reserved or ACPI entry of the
   boot memory map, touching no RAM) and say "IntelGraphicsMem": a driver
   cannot steer the kernel into copying it any other memory (config 0xFC is
   the driver's to write: the value read is the one firmware left at boot,
   kept before the gate opened). Not tried yet on an Intel machine. */
#define OPREGION_SIZE   0x2000u
#define OPREGION_VER    0x16            /* (u16: 0x0200 for 2.0) */
#define OPREGION_RVDA   0x3BA           /* (u64) */
#define OPREGION_RVDS   0x3C2           /* (u32) */
#define OPREGION_MAXVBT (1u << 20)

static int firmware_range(uint64_t pa, uint64_t len)
{
    int inside = 0;
    if (!pa || pa + len < pa)
        return 0;
    for (int i = 0; i < boot.nmmap; i++) {
        const struct boot_region *e = &boot.mmap[i];
        if (e->type == 1 && overlaps(pa, len, e->addr, e->len))
            return 0;                   /* (RAM: never) */
        if (e->type != 1 && pa >= e->addr && pa + len <= e->addr + e->len)
            inside = 1;
    }
    return inside;
}

static int is_intel_display(const struct gate *g)
{
    return g->pci.vendor == 0x8086 && (pci_read32(&g->pci, 0x08) >> 24) == 0x03;
}

static int copy_firmware(uint64_t pa, uint32_t len, uint8_t *to)
{
    if (!firmware_range(pa, len))
        return -1;
    const volatile uint8_t *m = ioremap(pa, len);
    if (!m)
        return -1;
    for (uint32_t i = 0; i < len; i++)
        to[i] = m[i];
    return 0;
}

static void opregion_find(struct gate *g)
{
    if (g->opregion_tried)
        return;
    g->opregion_tried = 1;
    if (!is_intel_display(g) || !g->asls)
        return;
    uint8_t *base = kmalloc(OPREGION_SIZE);
    if (!base)
        return;
    if (copy_firmware(g->asls, OPREGION_SIZE, base) < 0 || memcmp(base, "IntelGraphicsMem", 16)) {
        kprintf("rainyday: vfio: %s: no OpRegion at ASLS %#lx\n", g->name, (unsigned long)g->asls);
        kfree(base);
        return;
    }
    uint16_t ver;
    uint64_t rvda = 0;
    uint32_t rvds = 0;
    memcpy(&ver, base + OPREGION_VER, 2);
    if (ver >= 0x0200) {
        memcpy(&rvda, base + OPREGION_RVDA, 8);
        memcpy(&rvds, base + OPREGION_RVDS, 4);
    }
    uint32_t len = OPREGION_SIZE;
    if (rvda && rvds && rvds <= OPREGION_MAXVBT) {
        uint64_t vbt = ver == 0x0200 ? rvda : g->asls + rvda;   /* (2.0: absolute; 2.1 on: from the OpRegion) */
        uint8_t *all = kmalloc(OPREGION_SIZE + rvds);
        if (all && copy_firmware(vbt, rvds, all + OPREGION_SIZE) == 0) {
            memcpy(all, base, OPREGION_SIZE);
            uint16_t v21 = 0x0201;
            uint64_t rel = OPREGION_SIZE;
            if (ver == 0x0200)
                memcpy(all + OPREGION_VER, &v21, 2);
            memcpy(all + OPREGION_RVDA, &rel, 8);
            kfree(base);
            base = all;
            len = OPREGION_SIZE + rvds;
        } else {
            kfree(all);                 /* (the VBT left out: RVDA and RVDS said none) */
            memset(base + OPREGION_RVDA, 0, 12);
        }
    } else if (rvda || rvds)
        memset(base + OPREGION_RVDA, 0, 12);
    g->opregion = base;
    g->opregion_len = len;
    kprintf("rainyday: vfio: %s: OpRegion %u.%u, %u bytes\n", g->name, ver >> 8, ver & 0xFF, len);
}

/* ---- the legacy VGA ports (VFIO_PCI_VGA_REGION_INDEX) ----
   As Linux's vfio-pci gives a VGA device's: the region's offsets are the
   addresses, the I/O ports 0x3B0-0x3BB and 0x3C0-0x3DF (not the 0xA0000
   memory window: no driver here wants it). i915 writes the sequencer
   (0x3C4/0x3C5) to blank the VGA plane before turning it off, and reads
   and writes back the misc register after a power well comes on. The ports
   go to whichever device decodes legacy VGA, so only that one is given
   them: a display device on bus 0 when no bridge forwards VGA, or one below
   the bridge that does (bridge control bit 3), its I/O decoding asked by
   its owner. Another's ports (the boot console's card) stay out of reach. */
#define VGA_IO_LO1 0x3B0
#define VGA_IO_HI1 0x3BC
#define VGA_IO_LO2 0x3C0
#define VGA_IO_HI2 0x3E0
#define VGA_REGION_SIZE 0xC0000         /* (Linux's: the memory window's end) */

static int vga_compatible(const struct pci_dev *d)
{
    return pci_read32(d, 0x08) >> 8 == 0x030000;    /* (VGA-compatible: class 03, subclass 00, prog-if 00) */
}

/* the one device the legacy VGA ports reach: VGA-compatible, in the range
   a bridge forwards VGA to (bridge control's VGA Enable), else on bus 0;
   and the only VGA-compatible device there, gated or not. Two candidates
   (a second VGA card beside the boot console's): nobody gets the ports */
static int vga_decoder(const struct gate *g)
{
    if (!vga_compatible(&g->pci))
        return 0;
    int forwarded = 0;
    uint8_t lo = 0, hi = 0;
    struct pci_dev d;
    for (int n = 0; pci_nth(n, &d) == 0; n++) {
        uint32_t hdr = pci_read32(&d, 0x0C) >> 16 & 0x7F;
        if (hdr != 1 || !(pci_read32(&d, 0x3C) >> 16 & 0x08))
            continue;
        uint32_t buses = pci_read32(&d, 0x18);
        uint8_t sec = (uint8_t)(buses >> 8), sub = (uint8_t)(buses >> 16);
        if (forwarded++ == 0 || sub - sec < hi - lo)    /* (nested forwarding: the innermost range) */
            lo = sec, hi = sub;
    }
    if (g->pci.bus < lo || g->pci.bus > hi)
        return 0;                       /* (no forwarding: lo = hi = 0, bus 0 only) */
    int candidates = 0;
    for (int n = 0; pci_nth(n, &d) == 0; n++)
        if (d.bus >= lo && d.bus <= hi && vga_compatible(&d))
            candidates++;
    return candidates == 1;
}

static int vga_port_ok(uint64_t o, uint64_t n)
{
    return n && n <= 2 && ((o >= VGA_IO_LO1 && o + n <= VGA_IO_HI1) || (o >= VGA_IO_LO2 && o + n <= VGA_IO_HI2));
}

static long vga_rw(struct gate *g, uint64_t o, uint8_t *buf, uint64_t n, int write)
{
    if (!g->vga_ok || !vga_port_ok(o, n))   /* (bytes and words: VGA's registers) */
        return -EINVAL;
    uint16_t port = (uint16_t)o;
    if (write) {
        uint32_t v = 0;
        memcpy(&v, buf, n);
        if (n == 1)
            outb(port, (uint8_t)v);
        else
            outw(port, (uint16_t)v);
    } else {
        uint32_t v = n == 1 ? inb(port) : inw(port);
        memcpy(buf, &v, n);
    }
    return (long)n;
}

static int nregions(struct gate *g)
{
    return is_intel_display(g) && g->asls ? NREGIONS + 1 : NREGIONS;
}

long vfio_dev_rw(struct file *f, uint64_t *off, void *buf, uint64_t n, int write)
{
    struct gate *g = f->priv;
    int i = (int)(*off >> SHIFT);
    uint64_t o = *off & ((1ULL << SHIFT) - 1);
    long r;
    if (bar_index(g, i))
        r = bar_rw(g, i, o, buf, n, write);
    else if (i == IDX_CONFIG)
        r = config_rw(g, o, buf, n, write);
    else if (i == IDX_ROM && !write) {
        rom_find(g);
        if (o >= g->rom_len)
            return 0;
        r = (long)(n < g->rom_len - o ? n : g->rom_len - o);
        memcpy(buf, g->rom + o, (size_t)r);
    } else if (i == IDX_VGA) {
        r = vga_rw(g, o, buf, n, write);
    } else if (i == IDX_OPREGION && i < nregions(g) && !write) {
        opregion_find(g);
        if (o >= g->opregion_len)
            return 0;
        r = (long)(n < g->opregion_len - o ? n : g->opregion_len - o);
        memcpy(buf, g->opregion + o, (size_t)r);
    } else
        return -EINVAL;
    if (r > 0)
        *off += (uint64_t)r;
    return r;
}

/* a mappable region offset: its BAR's address, and whether write-combining
   (Rainyday's WC alias of a prefetchable BAR, include/uapi/rainyday/
   vfio_wc.h); 0: not mappable */
static uint64_t bar_region(struct gate *g, uint64_t off, uint64_t len, int *wc)
{
    int i = (int)(off >> SHIFT);
    uint64_t o = off & ((1ULL << SHIFT) - 1);
    *wc = 0;
    if (i >= RAINYDAY_VFIO_WC_INDEX(0) && i <= RAINYDAY_VFIO_WC_INDEX(5)) {
        i -= RAINYDAY_VFIO_WC_INDEX(0);
        if (!bar_index(g, i) || !(g->vbar_flags[i] & PCI_BAR_PREFETCH))
            return 0;                   /* (registers: never write-combining) */
        *wc = 1;
    }
    if (!bar_index(g, i) || !g->bar_mmap[i] || (o & (PAGE_SIZE - 1)))
        return 0;
    if (o >= g->bar_size[i] || len > PAGE_ROUND_UP(g->bar_size[i]) - o)
        return 0;
    return g->bar_pa[i] + o;
}

/* the PCI function a gated device's descriptor is (dev/dri.c: the card a
   server drives, for sysfs); -1: not one */
int vfio_dev_pci(struct file *f, struct pci_dev *out)
{
    if (f->kind != FILE_VFIO_DEV)
        return -1;
    *out = ((struct gate *)f->priv)->pci;
    return 0;
}

long vfio_dev_mmap(struct file *f, uint64_t len, int prot, uint64_t off)
{
    int wc;
    uint64_t pa = bar_region(f->priv, off, len, &wc);
    if (!pa)
        return -EINVAL;
    return uvm_map_device(current, len, prot, pa, wc, f);    /* (uncached but for a WC alias) */
}

/* a region offset's physical address, as vfio_dev_mmap would map it
   (dev/dri.c: a server's VRAM handed to its clients); 0: not mappable */
uint64_t vfio_dev_phys(struct file *f, uint64_t off, uint64_t len, int *wc)
{
    if (f->kind != FILE_VFIO_DEV)
        return 0;
    return bar_region(f->priv, off, len, wc);
}

long vfio_dev_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    struct gate *g = f->priv;
    switch (req) {
    case VFIO_DEVICE_GET_INFO: {
        uint32_t min = IOCTL_MINSZ(struct vfio_device_info, num_irqs);
        struct vfio_device_info ui, *u = &ui;   /* (its first min bytes: in, then out) */
        if (copy_from_user(u, arg, min))
            return -EFAULT;
        if (u->argsz < min)
            return -EINVAL;
        u->flags = VFIO_DEVICE_FLAGS_PCI |      /* (RESET: by a function-level reset) */
                   (can_flr(g) ? VFIO_DEVICE_FLAGS_RESET : 0);
        u->num_regions = (uint32_t)nregions(g);
        u->num_irqs = NIRQS;
        return copy_to_user(arg, u, min);
    }
    case VFIO_DEVICE_GET_REGION_INFO: {
        uint32_t min = IOCTL_MINSZ(struct vfio_region_info, offset);
        struct vfio_region_info ui, *u = &ui;
        if (copy_from_user(u, arg, min))
            return -EFAULT;
        if (u->argsz < min || u->index >= (uint32_t)nregions(g))
            return -EINVAL;
        int i = (int)u->index;
        u->offset = (uint64_t)i << SHIFT;
        u->cap_offset = 0;
        u->flags = 0;
        u->size = 0;
        if (bar_index(g, i)) {
            u->size = g->bar_size[i];
            u->flags = VFIO_REGION_INFO_FLAG_READ | VFIO_REGION_INFO_FLAG_WRITE |
                       (g->bar_mmap[i] ? VFIO_REGION_INFO_FLAG_MMAP : 0);
        } else if (i == IDX_CONFIG) {
            u->size = 256;
            u->flags = VFIO_REGION_INFO_FLAG_READ | VFIO_REGION_INFO_FLAG_WRITE;
        } else if (i == IDX_ROM) {
            rom_find(g);
            u->size = g->rom_len;
            u->flags = g->rom_len ? VFIO_REGION_INFO_FLAG_READ : 0;
        } else if (i == IDX_VGA && g->vga_ok) {
            u->size = VGA_REGION_SIZE;  /* (the ports only: the memory window refused) */
            u->flags = VFIO_REGION_INFO_FLAG_READ | VFIO_REGION_INFO_FLAG_WRITE;
        } else if (i == IDX_OPREGION) {     /* (its type said as a capability, as Linux) */
            opregion_find(g);
            struct vfio_region_info_cap_type ct = {
                { VFIO_REGION_INFO_CAP_TYPE, 1, 0 },
                VFIO_REGION_TYPE_PCI_VENDOR_TYPE | 0x8086, VFIO_REGION_SUBTYPE_INTEL_IGD_OPREGION };
            u->size = g->opregion_len;
            u->flags = (g->opregion_len ? VFIO_REGION_INFO_FLAG_READ : 0) | VFIO_REGION_INFO_FLAG_CAPS;
            uint32_t need = (uint32_t)sizeof *u + (uint32_t)sizeof ct;
            if (u->argsz < need) {      /* (too small: told how big, no chain) */
                u->argsz = need;
                return copy_to_user(arg, u, min);
            }
            u->cap_offset = sizeof *u;
            if (copy_to_user(arg + sizeof *u, &ct, sizeof ct))
                return -EFAULT;
            return copy_to_user(arg, u, sizeof *u);
        }
        return copy_to_user(arg, u, min);
    }
    case VFIO_DEVICE_GET_IRQ_INFO: {
        uint32_t min = IOCTL_MINSZ(struct vfio_irq_info, count);
        struct vfio_irq_info ui, *u = &ui;
        if (copy_from_user(u, arg, min))
            return -EFAULT;
        if (u->argsz < min || u->index >= NIRQS)
            return -EINVAL;
        u->count = (uint32_t)irq_count(g, (int)u->index);
        u->flags = !u->count ? 0 : u->index == IRQ_INTX ?
            VFIO_IRQ_INFO_EVENTFD | VFIO_IRQ_INFO_MASKABLE | VFIO_IRQ_INFO_AUTOMASKED :
            VFIO_IRQ_INFO_EVENTFD | VFIO_IRQ_INFO_NORESIZE;
        return copy_to_user(arg, u, min);
    }
    case VFIO_DEVICE_SET_IRQS:
        return set_irqs(g, arg);
    case RAINYDAY_VFIO_PM_SET:
    case RAINYDAY_VFIO_PM_GET:
    case RAINYDAY_VFIO_PM_ACK:
        return pm_ioctl(g, req, arg);
    case VFIO_DEVICE_RESET:             /* (asked, not started: reset saves what it puts back first) */
        if (!can_flr(g))
            return -ENOTTY;
        irqs_off(g);
        reset(g);
        return 0;
    }
    return -ENOTTY;
}

void vfio_dev_close(struct file *f)
{
    struct gate *g = f->priv;
    if (g->pm_held) {                   /* (closed asleep: its reset gives the command register back) */
        pci_write32(&g->pci, 0x04, g->pm_cmd);
        g->pm_held = 0;
    }
    release(g);
    g->dev_open = 0;
    if (g->pm_ev)
        file_close(g->pm_ev);
    g->pm_ev = 0;
    g->pm_event = RAINYDAY_VFIO_PM_NONE;
    wakeup(&pm_chan);
    if (!g->group_open)                 /* (the group went first) */
        unset_container(g);
}

/* ---- the container and the groups ---- */

int vfio_open(uint32_t rdev, struct file **out, int flags)
{
    struct file *f;
    if (rdev == DEV_VFIO) {
        struct vcont *c = kzalloc(sizeof *c);
        if (!c || !(f = file_new(FILE_VFIO_CONT, flags))) {
            kfree(c);
            return -ENOMEM;
        }
        f->priv = c;
        *out = f;
        return 0;
    }
    int n = (int)(rdev & 0xFF);
    if (n >= ngates || (!mmu && !noiommu_ok))
        return -ENODEV;
    struct gate *g = &gates[n];
    if (g->gone)
        return -ENODEV;
    if (!isolated(g) && !capable(CAP_SYS_RAWIO))  /* a trusted driver user only (0033, 0036) */
        return -EPERM;
    if (g->group_open || g->dev_open)
        return -EBUSY;                  /* (its device still someone's, or mapped: 0053) */
    if (!(f = file_new(FILE_VFIO_GROUP, flags)))
        return -ENOMEM;
    g->group_open = 1;
    f->priv = g;
    *out = f;
    return 0;
}

/* ---- type1: the container's DMA mappings, with an IOMMU ---- */

#define DMA_READ  VFIO_DMA_MAP_FLAG_READ
#define DMA_WRITE VFIO_DMA_MAP_FLAG_WRITE

/* in one of c's identity ranges (firmware's memory, not a pinned page) */
static int in_idmap(const struct vcont *c, uint64_t a)
{
    for (int i = 0; i < c->nidmap; i++)
        if (a >= c->idmap[i].base && a <= c->idmap[i].limit)
            return 1;
    return 0;
}

static int idmap_overlaps(const struct vcont *c, uint64_t iova, uint64_t size)
{
    for (int i = 0; i < c->nidmap; i++)
        if (iova <= c->idmap[i].limit && iova + size - 1 >= c->idmap[i].base)
            return 1;
    return 0;
}

/* g's reserved memory regions (the DMAR's RMRRs: Intel graphics' stolen
   memory and GTT) mapped identity in c's domain before g is attached, as
   Linux maps them for graphics: the device goes on reaching them. Only
   firmware's memory (a reserved or ACPI entry of the boot memory map, no
   RAM): an RMRR over RAM would hand the device the kernel's pages, and is
   refused. The owner cannot map over them, nor unmap them (MAP_DMA EINVAL,
   UNMAP_DMA leaves them); they go with the container. */
static void rmrr_map(struct vcont *c, struct gate *g)
{
    uint64_t base, limit;
    for (int n = 0; iommu_rmrr(&g->pci, n, &base, &limit) == 0; n++) {
        uint64_t b = PAGE_ROUND_DOWN(base), size = PAGE_ROUND_DOWN(limit) + PAGE_SIZE - b;
        if (in_idmap(c, b) && in_idmap(c, b + size - 1))
            continue;                   /* (another of its devices': there already) */
        if (!firmware_range(b, size) || c->nidmap == 8) {
            kprintf("rainyday: vfio: %s: RMRR %#lx-%#lx not firmware's memory (or too many): not mapped\n",
                    g->name, (unsigned long)base, (unsigned long)limit);
            continue;
        }
        uint64_t o = 0;
        for (; o < size; o += PAGE_SIZE)
            if (iommu_map(c->dom, b + o, b + o, IOMMU_WRITE) < 0)
                break;
        if (o < size) {                 /* (the owner had mapped there: its pages kept, the range not taken) */
            for (uint64_t k = 0; k < o; k += PAGE_SIZE)
                iommu_unmap(c->dom, b + k);
            kprintf("rainyday: vfio: %s: RMRR %#lx-%#lx already mapped by its owner: not mapped\n",
                    g->name, (unsigned long)base, (unsigned long)limit);
            continue;
        }
        c->idmap[c->nidmap].base = b;
        c->idmap[c->nidmap++].limit = b + size - 1;
        kprintf("rainyday: vfio: %s: RMRR %#lx-%#lx mapped identity\n", g->name, (unsigned long)base,
                (unsigned long)limit);
    }
    iommu_flush();
}

static void rmrr_unmap_all(struct vcont *c)
{
    for (int i = 0; i < c->nidmap; i++)
        for (uint64_t a = c->idmap[i].base; a < c->idmap[i].limit; a += PAGE_SIZE)
            iommu_unmap(c->dom, a);     /* (firmware's: nothing to unpin) */
    c->nidmap = 0;
    iommu_flush();
}

/* unmapped, the IOTLB flushed, and only then unpinned: a page unpinned
   first could be freed (its process had unmapped it: the pin was its last
   hold) and given out again while the device's IOTLB still reached it (the
   0163 audit's DMA class; Linux's order too). In batches, so a big range
   needs no list of its own; the caller's flush after finds nothing left. */
#define UNMAP_BATCH 64
static void unmap_range(struct vcont *c, uint64_t iova, uint64_t size, uint64_t *done)
{
    uint64_t batch[UNMAP_BATCH];
    int n = 0;
    for (uint64_t o = 0; o < size; o += PAGE_SIZE) {
        uint64_t pa = in_idmap(c, iova + o) ? 0 : iommu_unmap(c->dom, iova + o);  /* (an RMRR: stays) */
        if (pa) {
            batch[n++] = pa;
            if (done)
                *done += PAGE_SIZE;
        }
        if (n == UNMAP_BATCH || (n && o + PAGE_SIZE >= size)) {
            iommu_flush();
            for (int i = 0; i < n; i++)
                frame_unpin(batch[i]);  /* (the pins MAP_DMA took) */
            n = 0;
        }
    }
}

/* the process's pages at vaddr, made present and pinned, at iova. A page
   of a private writable region is made its own first (a write fault: one
   fork left shared is copied now, not after the device has it), so the
   process and its device go on sharing it; pinned, it is not copied on a
   write or a fork after (frame_pin, ticket 0056) */
static long map_dma(struct vcont *c, unsigned long arg)
{
    struct vfio_iommu_type1_dma_map m;
    if (copy_from_user(&m, arg, sizeof m))
        return -EFAULT;
    int write = (m.flags & DMA_WRITE) != 0;
    if (m.argsz < sizeof m || !(m.flags & (DMA_READ | DMA_WRITE)) || !m.size ||
        ((m.vaddr | m.iova | m.size) & (PAGE_SIZE - 1)) || m.iova + m.size < m.iova ||
        m.iova + m.size > iommu_iova_limit() || m.vaddr + m.size < m.vaddr || m.vaddr + m.size > USER_TOP ||
        idmap_overlaps(c, m.iova, m.size))
        return -EINVAL;                 /* (over an RMRR: reserved, as Linux's iova ranges say) */
    for (uint64_t o = 0; o < m.size; o += PAGE_SIZE) {
        uint64_t va = m.vaddr + o;
        struct vma *v = uvm_find(current, va);
        long r = -EFAULT;
        uint64_t pa = 0;
        if (v && (v->prot & PROT_READ) && (!write || (v->prot & PROT_WRITE)) && !(v->flags & VMA_IO) &&
            uvm_fault_wait(current, va, write || (!v->shared && (v->prot & PROT_WRITE))) == 0 &&
            (pa = PAGE_ROUND_DOWN(uvm_lookup(current, va)))) {
            frame_pin(pa);              /* held while the device may reach it */
            r = iommu_map(c->dom, m.iova + o, pa, write ? IOMMU_WRITE : 0);
            if (r < 0)
                frame_unpin(pa);
        }
        if (r < 0) {
            unmap_range(c, m.iova, o, 0);
            iommu_flush();
            return r;
        }
    }
    iommu_flush();
    return 0;
}

static long unmap_dma(struct vcont *c, unsigned long arg)
{
    uint32_t min = IOCTL_MINSZ(struct vfio_iommu_type1_dma_unmap, size);
    struct vfio_iommu_type1_dma_unmap ui, *u = &ui;
    if (copy_from_user(u, arg, min))
        return -EFAULT;
    if (u->argsz < min || ((u->iova | u->size) & (PAGE_SIZE - 1)) || u->iova + u->size < u->iova ||
        u->iova + u->size > iommu_iova_limit())
        return -EINVAL;                 /* (as MAP_DMA: no more than there may be; 2^64 was a
                                           2^52-page walk under the big lock, the second audit) */
    uint64_t done = 0;
    unmap_range(c, u->iova, u->size, &done);
    iommu_flush();
    u->size = done;
    return copy_to_user(arg, u, min);   /* (unmapped either way, as Linux) */
}

static void attach_all(struct vcont *c)
{
    for (int i = 0; i < ngates; i++)
        if (gates[i].container && gates[i].container->priv == c) {
            rmrr_map(c, &gates[i]);
            iommu_attach(c->dom, &gates[i].pci);
        }
}

long vfio_cont_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    struct vcont *c = f->priv;
    switch (req) {
    case VFIO_GET_API_VERSION:
        return VFIO_API_VERSION;
    case VFIO_CHECK_EXTENSION:
        if (mmu)
            return arg == TYPE1_TYPE || arg == TYPE1V2_TYPE;
        return arg == NOIOMMU_TYPE && noiommu_ok;
    case VFIO_SET_IOMMU:
        if (!c->groups || c->type)
            return -EINVAL;
        if (mmu) {
            if (arg != TYPE1_TYPE && arg != TYPE1V2_TYPE)
                return -EINVAL;
            if (!c->dom && !(c->dom = iommu_domain_new()))
                return -ENOMEM;
            c->type = (int)arg;
            attach_all(c);
            return 0;
        }
        if (arg != NOIOMMU_TYPE || !noiommu_ok)
            return -EINVAL;
        c->type = NOIOMMU_TYPE;
        return 0;
    case VFIO_IOMMU_GET_INFO: {
        if (!c->dom)
            return -EINVAL;
        uint32_t min = IOCTL_MINSZ(struct vfio_iommu_type1_info, iova_pgsizes);
        struct vfio_iommu_type1_info ui, *u = &ui;
        if (copy_from_user(u, arg, min))
            return -EFAULT;
        if (u->argsz < min)
            return -EINVAL;
        u->flags = VFIO_IOMMU_INFO_PGSIZES;
        u->iova_pgsizes = PAGE_SIZE;
        return copy_to_user(arg, u, min);
    }
    case VFIO_IOMMU_MAP_DMA:
        return c->dom && c->type ? map_dma(c, arg) : -EINVAL;
    case VFIO_IOMMU_UNMAP_DMA:
        return c->dom && c->type ? unmap_dma(c, arg) : -EINVAL;
    }
    return -ENOTTY;
}

void vfio_cont_close(struct file *f)
{
    struct vcont *c = f->priv;
    if (c->dom) {
        rmrr_unmap_all(c);              /* (not pinned pages: the leaf would unpin them) */
        iommu_domain_free(c->dom, frame_unpin); /* (its devices left already: they held it) */
    }
    kfree(c);
}

/* the invariants unit's (mm/invariants.c): with an IOMMU, a gated device
   reaches its container's domain once that is set up, else nothing (not
   untranslated, not an old domain: a closed driver's device reaches
   nothing); leaf sees each page every domain maps (they must be pinned).
   0, or what broke (*bad: the device) */
static void (*audit_leaf)(uint64_t pa, void *arg);
static struct vcont *audit_c;

static void audit_skip_idmap(uint64_t pa, void *arg)
{
    if (!in_idmap(audit_c, pa))         /* (an RMRR's page is firmware's, never pinned: checked when mapped) */
        audit_leaf(pa, arg);
}

const char *vfio_audit(void (*leaf)(uint64_t pa, void *arg), void *arg, const char **bad)
{
    for (int i = 0; i < ngates; i++) {
        struct gate *g = &gates[i];
        struct vcont *c = g->container ? g->container->priv : 0;
        *bad = g->name;
        if (!mmu)
            continue;                   /* (no IOMMU: the device reaches everything; trusted drivers only) */
        int is = iommu_context_is(&g->pci, c ? c->dom : 0);
        if (g->gone) {                  /* given back (vfio_unbind): as it was, or still blocked */
            if (is != (g->touched ? 0 : 2))
                return g->touched ? "vfio: a device given back after a driver had it is not blocked"
                                  : "vfio: a device given back untouched is not as it was (pass-through)";
            continue;
        }
        if (c && c->dom && c->type) {
            if (is != 1)
                return "vfio: a gated device not on its container's domain";
        } else if (is != 0) {
            return "vfio: a gated device without a set-up container is not blocked";
        }
        int first = 1;                  /* (a container's domain walked once, with its first device) */
        for (int j = 0; j < i; j++)
            first &= !(c && gates[j].container && gates[j].container->priv == c);
        if (c && c->dom && first) {
            audit_leaf = leaf;
            audit_c = c;
            iommu_domain_each(c->dom, audit_skip_idmap, arg);
        }
    }
    *bad = 0;
    return 0;
}

static void unset_container(struct gate *g)
{
    if (!g->container)
        return;
    struct vcont *c = g->container->priv;
    if (c->dom)
        iommu_detach(&g->pci);          /* blocked again */
    if (--c->groups == 0)
        c->type = 0;
    file_close(g->container);
    g->container = 0;
}

long vfio_group_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    struct gate *g = f->priv;
    switch (req) {
    case VFIO_GROUP_GET_STATUS: {
        struct vfio_group_status ui, *u = &ui;
        if (copy_from_user(u, arg, sizeof *u))
            return -EFAULT;
        if (u->argsz < sizeof *u)
            return -EINVAL;
        u->flags = VFIO_GROUP_FLAGS_VIABLE | (g->container ? VFIO_GROUP_FLAGS_CONTAINER_SET : 0);
        return copy_to_user(arg, u, sizeof *u);
    }
    case VFIO_GROUP_SET_CONTAINER: {
        int32_t cfd;
        if (get_user(cfd, arg))
            return -EFAULT;
        struct file *c = fd_get(cfd);
        if (!c || c->kind != FILE_VFIO_CONT)
            return -EBADF;
        if (g->container)
            return -EINVAL;
        g->container = file_dup(c);
        struct vcont *vc = c->priv;
        vc->groups++;
        if (vc->dom && vc->type) {      /* (a container already in use: this device joins it) */
            rmrr_map(vc, g);
            iommu_attach(vc->dom, &g->pci);
        }
        return 0;
    }
    case VFIO_GROUP_UNSET_CONTAINER:
        if (!g->container || g->dev_open)
            return -EBUSY;
        unset_container(g);
        return 0;
    case VFIO_GROUP_GET_DEVICE_FD: {
        if (!g->container || !((struct vcont *)g->container->priv)->type)
            return -EINVAL;
        char name[16];
        if (copy_from_user(name, arg, 13))
            return -EFAULT;
        if (!g->container || !((struct vcont *)g->container->priv)->type)
            return -EINVAL;             /* (again: the copy may have slept) */
        if (name[12] || strcmp(name, g->name) != 0)
            return -ENODEV;
        if (g->dev_open)
            return -EBUSY;
        struct file *d = file_new(FILE_VFIO_DEV, 2);    /* O_RDWR */
        if (!d)
            return -ENOMEM;
        d->priv = g;
        int fd = fd_install(d, 0, 1);       /* (close-on-exec, as on Linux) */
        if (fd < 0) {
            kfree(d);
            return fd;
        }
        vbar_reset(g);
        g->vintx_off = 0;
        g->vpower = 0;
        g->dev_open = 1;
        g->touched = 1;
        return fd;
    }
    }
    return -ENOTTY;
}

void vfio_group_close(struct file *f)
{
    struct gate *g = f->priv;
    if (!g->dev_open)
        unset_container(g);
    g->group_open = 0;
}

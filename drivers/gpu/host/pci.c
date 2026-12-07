/* drivers/gpu: the PCI device the gate gave this process (VFIO, through
   drivers/lib/vfiodev), for kern/pcib.c: its address, its configuration
   space, and its memory BARs registered for hc_mapdev (uncached, or by
   Rainyday's write-combining alias). One device for now: the first group
   in /dev/vfio, or $GPU_VFIO_GROUP. */
#define _GNU_SOURCE
#include "hc.h"
#include "../../lib/vfiodev.h"
#include <rainyday/vfio_wc.h>
#include <linux/vfio.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <pthread.h>
#include <fcntl.h>

static struct vfiodev *dev;
void istolen_find(struct vfiodev *dev);
static int loc[4];

/* the ROM (the video BIOS): GPU_ROM=FILE, a dump of the card's (Linux:
   echo 1 > /sys/bus/pci/devices/D/rom; cat it), else the gate's ROM
   region (the kernel's copy: ACPI's VFCT, the ROM BAR, or the legacy
   shadow of the boot display: kernel/dev/vfio.c). Shown to the driver as a ROM BAR of ours (configuration
   space 0x30, sized as hardware's) at an address only this process uses,
   just below the firmware's flash (no BAR is there), mapped as the copy */
static uint8_t *rom;
static size_t romlen, romsz;            /* (romsz: the BAR's size, a power of two) */
static uint32_t rombar;                 /* the register: address, enable bit */
static uint64_t rompa;

/* the copy in rom (romsz bytes, n of them the image) shown as a ROM BAR */
static void rom_set(size_t n)
{
    romlen = n;
    rompa = 0xff000000u - romsz;
    rombar = (uint32_t)rompa;            /* (decode off until the driver enables it) */
    hc_devregion_add_mem(rompa, romsz, rom);
}

static void rom_load(void)
{
    const char *path = hc_getenv("GPU_ROM");
    if (!path)
        return;
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "gpu: GPU_ROM %s: cannot open\n", path);
        return;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > (16 << 20)) {
        fclose(f);
        return;
    }
    for (romsz = 2048; romsz < (size_t)n || romsz < (128u << 10); romsz <<= 1)
        ;
    rom = calloc(1, romsz);
    if (!rom || fread(rom, 1, (size_t)n, f) != (size_t)n) {
        free(rom);
        rom = 0;
        fclose(f);
        return;
    }
    fclose(f);
    rom_set((size_t)n);
}

/* the gate's ROM region, when no file was given */
static void rom_region(void)
{
    int fd = vfiodev_device_fd(dev);
    struct vfio_region_info ri = { .argsz = sizeof ri, .index = VFIO_PCI_ROM_REGION_INDEX };
    if (rom || fd < 0 || ioctl(fd, VFIO_DEVICE_GET_REGION_INFO, &ri) < 0 || !ri.size || ri.size > (16u << 20))
        return;
    for (romsz = 2048; romsz < ri.size || romsz < (128u << 10); romsz <<= 1)
        ;
    rom = calloc(1, romsz);
    if (!rom || pread(fd, rom, ri.size, (off_t)ri.offset) != (ssize_t)ri.size) {
        free(rom);
        rom = 0;
        return;
    }
    rom_set(ri.size);
}

/* Intel graphics' OpRegion (the gate's device-specific region of type
   VFIO_REGION_TYPE_PCI_VENDOR_TYPE|0x8086, IGD_OPREGION: the kernel's copy
   of what firmware left at config 0xFC ASLS, the extended VBT after it as
   version 2.1): copied once and registered at ASLS, so i915's
   memremap(asls) and memremap(asls + rvda) find it, as on bare metal. Our
   copy says no SWSCI mailbox: its SMI calls would reach firmware working on
   the real OpRegion, not this one (the other mailboxes are read only;
   what i915 writes into them stays here, as in a Linux guest's copy). */
#define OPREGION_MBOXES 0x58
#define MBOX_SWSCI      (1u << 1)
static void opregion_region(void)
{
    int fd = vfiodev_device_fd(dev);
    struct vfio_device_info di = { .argsz = sizeof di };
    if (fd < 0 || ioctl(fd, VFIO_DEVICE_GET_INFO, &di) < 0)
        return;
    for (uint32_t i = VFIO_PCI_NUM_REGIONS; i < di.num_regions; i++) {
        union { struct vfio_region_info ri; char b[256]; } u;
        memset(&u, 0, sizeof u);
        u.ri.argsz = sizeof u;
        u.ri.index = i;
        if (ioctl(fd, VFIO_DEVICE_GET_REGION_INFO, &u) < 0 || !(u.ri.flags & VFIO_REGION_INFO_FLAG_CAPS) ||
            !u.ri.cap_offset || u.ri.cap_offset + sizeof(struct vfio_region_info_cap_type) > sizeof u)
            continue;
        struct vfio_region_info_cap_type ct;
        memcpy(&ct, u.b + u.ri.cap_offset, sizeof ct);
        if (ct.header.id != VFIO_REGION_INFO_CAP_TYPE || ct.type != (VFIO_REGION_TYPE_PCI_VENDOR_TYPE | 0x8086) ||
            ct.subtype != VFIO_REGION_SUBTYPE_INTEL_IGD_OPREGION || !u.ri.size || u.ri.size > (2u << 20))
            continue;
        uint32_t asls = vfiodev_cfg_read(dev, 0xFC, 4);
        if (!asls || asls == 0xFFFFFFFFu)
            return;
        unsigned long long base = asls & ~0xFFFull, pad = asls - base;
        size_t len = (size_t)((pad + u.ri.size + 0xFFF) & ~0xFFFull);
        uint8_t *mem = aligned_alloc(4096, len);
        if (!mem)
            return;
        memset(mem, 0, len);
        if (pread(fd, mem + pad, u.ri.size, (off_t)u.ri.offset) != (ssize_t)u.ri.size) {
            free(mem);
            return;
        }
        uint32_t mb;
        memcpy(&mb, mem + pad + OPREGION_MBOXES, 4);
        mb &= ~MBOX_SWSCI;
        memcpy(mem + pad + OPREGION_MBOXES, &mb, 4);
        if (hc_devregion_add_mem(base, len, mem) < 0) {
            free(mem);
            return;
        }
        if (hc_getenv("GPU_VERBOSE"))
            fprintf(stderr, "drmhost: OpRegion at %#x, %llu bytes (the gate's region %u)\n", asls,
                    (unsigned long long)u.ri.size, i);
        return;
    }
}

/* port I/O for the kernel side (fbsd/machine/cpufunc.h): the legacy VGA
   ports through the gate's VGA region (the device decoding VGA only: the
   kernel says so by the region's size), a port in one of the device's I/O
   BARs through that BAR; anything else reads all ones, takes no writes */
unsigned int hc_ioport(unsigned int port, int width, int write, unsigned int v)
{
    static int said;
    int fd = dev ? vfiodev_device_fd(dev) : -1;
    if (fd >= 0 && ((port >= 0x3B0 && port + (unsigned)width <= 0x3BC) || (port >= 0x3C0 && port + (unsigned)width <= 0x3E0)) &&
        width <= 2) {
        static struct vfio_region_info vga;
        static int looked;
        if (!looked) {
            vga.argsz = sizeof vga;
            vga.index = VFIO_PCI_VGA_REGION_INDEX;
            if (ioctl(fd, VFIO_DEVICE_GET_REGION_INFO, &vga) < 0)
                vga.size = 0;
            looked = 1;
        }
        if (vga.size) {
            uint32_t x = write ? v : 0;
            ssize_t r = write ? pwrite(fd, &x, (size_t)width, (off_t)(vga.offset + port))
                              : pread(fd, &x, (size_t)width, (off_t)(vga.offset + port));
            if (r == width)
                return write ? 0 : x;
        }
    }
    for (int n = 0; dev && n < 6; n++) {
        uint64_t pa, size, off;
        int bfd, io;
        if (vfiodev_bar_info(dev, n, &pa, &size, &bfd, &off, &io) == 0 && io && port >= pa &&
            port + (uint64_t)width <= pa + size) {
            if (write) {
                vfiodev_io_write(dev, n, (int)(port - pa), width, v);
                return 0;
            }
            return vfiodev_io_read(dev, n, (int)(port - pa), width);
        }
    }
    if (!said++)
        fprintf(stderr, "drmhost: port %#x (%d bytes) is not the device's: %s\n", port, width,
                write ? "the write dropped" : "read as all ones");
    return write ? 0 : width == 1 ? 0xFFu : width == 2 ? 0xFFFFu : 0xFFFFFFFFu;
}

const void *hc_pci_rom(size_t *len)
{
    *len = romsz;
    return rom;
}

/* configuration space 0x30-0x33 when there is a ROM of ours: 1, *v */
static int rom_cfg(int reg, uint32_t *v, int width, int write)
{
    if (!rom || reg < 0x30 || reg + width > 0x34)
        return 0;
    int sh = (reg - 0x30) * 8;
    uint32_t mask = (width == 4 ? 0xffffffffu : ((1u << (width * 8)) - 1)) << sh;
    if (!write) {
        *v = (rombar & mask) >> sh;
        return 1;
    }
    uint32_t nv = (rombar & ~mask) | ((*v << sh) & mask);
    rombar = (nv & ~(uint32_t)(romsz - 1) & 0xfffff800u) | (nv & 1);
    return 1;
}
/* GPU_FAKE_PCI: tests on the host, no device. =1 an empty bus (the
   bridge); =bochs bochs-display's configuration space at 0:2.0 (IDs,
   class, two memory BARs that size as hardware's), its BARs unmapped (the
   driver's probe runs to its first register access) */
static int fake;
static uint32_t fcfg[64];
static const uint32_t fbar_size[6] = { 16 << 20, 0, 4096, 0, 0, 0 };

static void fake_bochs(void)
{
    fcfg[0] = 0x11111234;                /* device, vendor */
    fcfg[1] = 0x00000002;                /* status, command: memory */
    fcfg[2] = 0x03800002;                /* class 03-80-00, revision 2 */
    fcfg[4] = 0xfd000008;                /* BAR0 prefetchable memory, 32-bit */
    fcfg[6] = 0xfebcc000;                /* BAR2 memory */
    fcfg[11] = 0x11001af4;               /* subsystem */
    loc[2] = 2;
    /* the BARs as memory (memfds, registered as the gate's are): the
       framebuffer, and the registers bochs checks before anything else:
       VBE's ID (0xb0c5) and video memory (in 64 KiB) at 0x500 + 2*index.
       Writes stick; nothing behind them (no scanout). */
    void *va;
    int fd = hc_memfd(16 << 20, &va);
    if (fd >= 0)
        hc_devregion_add(0xfd000000, 16 << 20, fd, 0, -1);
    fd = hc_memfd(4096, &va);
    if (fd >= 0) {
        uint16_t *r = (uint16_t *)((char *)va + 0x500);
        r[0] = 0xb0c5;
        r[0xa] = 256;
        hc_devregion_add(0xfebcc000, 4096, fd, 0, -1);
    }
}

/* Other functions on the gated device's bus, read-only copies: i915 reads
   the host bridge's MCHBAR and GMCH (0:00.0, soc/intel_gmch.c) and finds
   the PCH by its ISA bridge (class 0601, soc/intel_pch.c), and the gate
   gives this process its own device only. The policy is gpud's: as root
   it copies sysfs's config (all 256 bytes only for CAP_SYS_ADMIN) of
   those, for Intel's integrated graphics, into the directory
   $GPU_PCI_RO names, one file each, named by slot and function ("00.0",
   "1f.0"). Read-only here: writes go nowhere (i915 writes the bridge only
   to turn on an MCHBAR the firmware left off; on a running machine it is on). */
#define NRO 4
static struct { int slot, func; uint8_t cfg[256]; } ro[NRO];
static int nro;

static void ro_load(void)
{
    const char *d = hc_getenv("GPU_PCI_RO");
    if (!d || !*d)
        return;
    for (int slot = 0; slot < 32 && nro < NRO; slot++)
        for (int func = 0; func < 8 && nro < NRO; func++) {
            char p[512];
            snprintf(p, sizeof p, "%s/%02x.%x", d, slot, func);
            int fd = open(p, O_RDONLY | O_CLOEXEC);
            if (fd < 0)
                continue;
            ssize_t n = read(fd, ro[nro].cfg, sizeof ro[nro].cfg);
            close(fd);
            uint8_t *c = ro[nro].cfg;
            if (n != (ssize_t)sizeof ro[nro].cfg || (c[0] | c[1] << 8) == 0xffff ||
                (slot == loc[2] && func == loc[3]))
                continue;
            ro[nro].slot = slot, ro[nro].func = func;
            if (hc_getenv("GPU_VERBOSE"))
                fprintf(stderr, "drmhost: %02x.%x (%04x:%04x, class %02x%02x) shown read-only, from %s\n", slot, func,
                        c[0] | c[1] << 8, c[2] | c[3] << 8, c[11], c[10], p);
            nro++;
        }
}

int hc_pci_ro_read(int slot, int func, int reg, int width, unsigned *v)
{
    for (int k = 0; k < nro; k++) {
        if (ro[k].slot != slot || ro[k].func != func)
            continue;
        if (reg < 0 || reg + width > 256) {
            *v = width == 1 ? 0xffu : width == 2 ? 0xffffu : 0xffffffffu;
            return 1;
        }
        unsigned r = 0;
        for (int i = width - 1; i >= 0; i--)
            r = r << 8 | ro[k].cfg[reg + i];
        *v = r;
        return 1;
    }
    return 0;
}

/* the device opened: 1, or 0 (none; *why says) */
int hc_pci_open(const char **why)
{
    if (dev || fake)
        return 1;
    rom_load();
    const char *fk = hc_getenv("GPU_FAKE_PCI");
    if (fk) {
        fake = 1;
        if (strcmp(fk, "bochs") == 0)
            fake_bochs();
        else
            memset(fcfg, 0xff, sizeof fcfg);
        return 1;
    }
    dev = vfiodev_open(hc_getenv("GPU_VFIO_GROUP"), 0, why);
    if (!dev)
        return 0;
    unsigned d, b, s, f;
    if (sscanf(vfiodev_name(dev), "%x:%x:%x.%x", &d, &b, &s, &f) != 4) {
        *why = "its name";
        vfiodev_close(dev);
        dev = 0;
        return 0;
    }
    loc[0] = (int)d, loc[1] = (int)b, loc[2] = (int)s, loc[3] = (int)f;
    rom_region();
    opregion_region();
    istolen_find(dev);
    ro_load();                  /* (host/istolen.c: i915's stolen memory, Intel graphics only) */
    for (int n = 0; n < 6; n++) {
        uint64_t pa, size, off;
        int fd, io;
        if (vfiodev_bar_info(dev, n, &pa, &size, &fd, &off, &io) == 0 && !io && pa)
            hc_devregion_add(pa, size, fd, (long long)off, (long long)RAINYDAY_VFIO_WC_OFFSET(n));
    }
    return 1;
}

/* the gated device's VFIO descriptor, or -1 (fake, or none) */
int hc_pci_devfd(void) { return dev ? vfiodev_device_fd(dev) : -1; }

void hc_pci_loc(int *domain, int *bus, int *slot, int *func)
{
    *domain = loc[0], *bus = loc[1], *slot = loc[2], *func = loc[3];
}

unsigned hc_pci_cfg_read(int reg, int width)
{
    uint32_t rv;
    if (rom_cfg(reg, &rv, width, 0))
        return rv;
    if (dev)
        return vfiodev_cfg_read(dev, reg, width);
    if (reg < 0 || reg + width > (int)sizeof fcfg)
        return width == 1 ? 0xffu : width == 2 ? 0xffffu : 0xffffffffu;
    uint32_t v = fcfg[reg / 4] >> (reg % 4 * 8);
    return width == 4 ? v : v & ((1u << (width * 8)) - 1);
}

void hc_pci_cfg_write(int reg, unsigned v, int width)
{
    uint32_t wv = v;
    if (rom_cfg(reg, &wv, width, 1))
        return;
    if (dev) {
        vfiodev_cfg_write(dev, reg, v, width);
        return;
    }
    if (reg < 0 || reg + width > (int)sizeof fcfg || fcfg[0] == 0xffffffffu)
        return;
    if (reg >= 0x10 && reg < 0x28 && width == 4) {         /* a BAR: sizing as hardware's */
        int n = (reg - 0x10) / 4;
        uint32_t sz = fbar_size[n], fl = fcfg[reg / 4] & 0xf;
        fcfg[reg / 4] = sz ? ((v & ~(sz - 1)) | fl) : 0;
        return;
    }
    if (reg == 4 || reg == 6) {                             /* command (status: read-only here) */
        if (width == 2 && reg == 4)
            fcfg[1] = (fcfg[1] & 0xffff0000u) | (v & 0xffff);
        else if (width == 4)
            fcfg[1] = (fcfg[1] & 0xffff0000u) | (v & 0xffff);
        return;
    }
    if (reg >= 0x40) {
        uint32_t mask = width == 4 ? 0xffffffffu : ((1u << (width * 8)) - 1) << (reg % 4 * 8);
        fcfg[reg / 4] = (fcfg[reg / 4] & ~mask) | ((v << (reg % 4 * 8)) & mask);
    }
}
const char *hc_pci_name(void) { return dev ? vfiodev_name(dev) : "none"; }

/* ---- DMA memory: the device's to reach (the gate's: vfiodev's chunks,
   real bus addresses; without an IOMMU those are physical). The kernel
   side's pages come from here once the device is open, and bus_dma maps
   only this: any other address is refused, never passed to the device. A
   fake device (GPU_FAKE_PCI) gets aligned memory whose "bus address" is
   its own address: nothing DMAs to it. ---- */

void *hc_dma_alloc(size_t len, size_t align, size_t boundary, unsigned long long *bus)
{
    uint64_t b = 0;
    void *va = 0;
    if (dev)
        va = vfiodev_dma_alloc(dev, len, align < 4096 ? 4096 : align, boundary, &b);
    else if (fake && (va = hc_aligned(align < 4096 ? 4096 : align, len))) {
        memset(va, 0, len);
        b = (uintptr_t)va;
    }
    if (va && bus)
        *bus = b;
    return va;
}

/* va's DMA memory (hc_dma_alloc's): 1, freed; 0, not DMA memory */
int hc_dma_free(void *va, size_t len)
{
    if (dev) {
        if (!vfiodev_dma_bus(dev, va))
            return 0;
        vfiodev_dma_free(dev, va, len);
        return 1;
    }
    return 0;                           /* (fake: plain memory, the caller frees it) */
}

/* the bus address of [va, va+len) if it is DMA memory, contiguous for the
   device; 0 if not */
/* user memory mapped for the device in one run of bus addresses
   (hc_dma_map_user's, with an IOMMU): bus_dma finds it here too (an
   anonymous object's memfd: kern/vm.c). Without an IOMMU a range's pages
   are not one run: not noted, so bus_dma refuses them. */
#define NUSER 8192
static struct { const char *va; size_t len; unsigned long long bus; } users[NUSER];
static int nusers;
static pthread_mutex_t ulock = PTHREAD_MUTEX_INITIALIZER;

static unsigned long long user_bus(const void *va, size_t len)
{
    unsigned long long b = 0;
    pthread_mutex_lock(&ulock);
    for (int i = 0; i < nusers; i++)
        if ((const char *)va >= users[i].va && (const char *)va + len <= users[i].va + users[i].len) {
            b = users[i].bus + (unsigned long long)((const char *)va - users[i].va);
            break;
        }
    pthread_mutex_unlock(&ulock);
    return b;
}

unsigned long long hc_dma_bus(const void *va, size_t len)
{
    if (!len)
        return 0;
    if (!dev)
        return fake ? (uintptr_t)va : 0;
    uint64_t b = vfiodev_dma_bus(dev, va), e = vfiodev_dma_bus(dev, (const char *)va + len - 1);
    if (b && e == b + len - 1)
        return b;
    return user_bus(va, len);
}

int hc_dma_ready(void) { return dev || fake; }

int hc_dma_map_user(void *va, size_t len, unsigned long long *bus)
{
    if (dev) {
        if (vfiodev_dma_map_user(dev, va, len, (uint64_t *)bus) < 0)
            return -1;
        size_t n = (len + 4095) / 4096, i = 1;
        while (i < n && bus[i] == bus[0] + i * 4096)
            i++;
        pthread_mutex_lock(&ulock);
        if (i == n && nusers < NUSER)
            users[nusers++] = (typeof(users[0])){ va, n * 4096, bus[0] };
        pthread_mutex_unlock(&ulock);
        return 0;
    }
    if (!fake)
        return -1;
    for (size_t i = 0; i < (len + 4095) / 4096; i++)   /* (fake: the addresses as they are) */
        bus[i] = (uintptr_t)va + i * 4096;
    return 0;
}

void hc_dma_unmap_user(void *va, size_t len, unsigned long long bus0)
{
    pthread_mutex_lock(&ulock);
    for (int i = 0; i < nusers; i++)
        if (users[i].va == va) {
            users[i] = users[--nusers];
            break;
        }
    pthread_mutex_unlock(&ulock);
    if (dev)
        vfiodev_dma_unmap_user(dev, va, len, bus0);
}

/* ---- the interrupt: the one vector the gate gives (vfiodev_irq_single:
   MSI, else the INTx pin), an eventfd ---- */

#include <poll.h>
#include <unistd.h>

static int irqfd = -2;                  /* (-2: not asked yet; -1: none) */

/* 1 if the device has an interrupt for us (set up on first ask) */
int hc_pci_irq(void)
{
    if (irqfd == -2) {
        irqfd = -1;
        if (dev && vfiodev_irq_single(dev) >= 0)
            irqfd = vfiodev_irq(dev, 0);
    }
    return irqfd >= 0;
}

/* wait up to ms for it: 1 it fired (consumed), 0 not (or no interrupt) */
int hc_pci_irq_wait(int ms)
{
    if (irqfd < 0)
        return 0;
    struct pollfd p = { .fd = irqfd, .events = POLLIN };
    if (poll(&p, 1, ms) != 1)
        return 0;
    uint64_t n;
    return read(irqfd, &n, sizeof n) == (ssize_t)sizeof n;
}

/* handled: the pin unmasked again (MSI: nothing) */
void hc_pci_irq_done(void)
{
    if (dev && irqfd >= 0)
        vfiodev_irq_done(dev, 0);
}

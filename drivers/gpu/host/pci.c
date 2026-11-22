/* drivers/gpu: the PCI device the gate gave this process (VFIO, through
   drivers/lib/vfiodev), for kern/pcib.c: its address, its configuration
   space, and its memory BARs registered for hc_mapdev (uncached, or by
   Rainyday's write-combining alias). One device for now: the first group
   in /dev/vfio, or $GPU_VFIO_GROUP. */
#define _GNU_SOURCE
#include "hc.h"
#include "../../lib/vfiodev.h"
#include <rainyday/vfio_wc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct vfiodev *dev;
static int loc[4];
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

/* the device opened: 1, or 0 (none; *why says) */
int hc_pci_open(const char **why)
{
    if (dev || fake)
        return 1;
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
    for (int n = 0; n < 6; n++) {
        uint64_t pa, size, off;
        int fd, io;
        if (vfiodev_bar_info(dev, n, &pa, &size, &fd, &off, &io) == 0 && !io && pa)
            hc_devregion_add(pa, size, fd, (long long)off, (long long)RAINYDAY_VFIO_WC_OFFSET(n));
    }
    return 1;
}

void hc_pci_loc(int *domain, int *bus, int *slot, int *func)
{
    *domain = loc[0], *bus = loc[1], *slot = loc[2], *func = loc[3];
}

unsigned hc_pci_cfg_read(int reg, int width)
{
    if (dev)
        return vfiodev_cfg_read(dev, reg, width);
    if (reg < 0 || reg + width > (int)sizeof fcfg)
        return width == 1 ? 0xffu : width == 2 ? 0xffffu : 0xffffffffu;
    uint32_t v = fcfg[reg / 4] >> (reg % 4 * 8);
    return width == 4 ? v : v & ((1u << (width * 8)) - 1);
}

void hc_pci_cfg_write(int reg, unsigned v, int width)
{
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

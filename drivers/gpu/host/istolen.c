/* drivers/gpu: Intel graphics' stolen memory (the RAM firmware sets aside
   for the GPU: its framebuffer at boot, the GTT's backing) for i915, which
   takes it from intel_graphics_stolen_base/size as FreeBSD's early quirks
   (sys/x86/pci/pci_early_quirks.c) leave them. The same decoding, from the
   gated device's own configuration space: BSM (0x5c; gen11 on: 0xc0, 0xc4)
   and GMCH (0x50) by generation, the IDs from FreeBSD's table. The kernel
   maps the range identity in the device's IOMMU domain (the DMAR's RMRR,
   dev/vfio.c), so the GPU reaches it as on bare metal; the driver never
   maps it itself. Not gen3 (its size is in the host bridge's
   configuration, which the gate does not give): size 0, no stolen memory. */
#include "hc.h"
#include "../../lib/vfiodev.h"
#include <stdint.h>
#include <stdio.h>

#define MiB(x) ((uint64_t)(x) << 20)
enum gen { GEN3 = 1, GEN6, GEN8, GEN9, CHV, GEN11 };
struct pci_device_id { uint32_t vendor, device; const void *data; };
static const int g3 = GEN3, g6 = GEN6, g8 = GEN8, g9 = GEN9, gchv = CHV, g11 = GEN11;
#include <x86/pci/pci_early_quirks.h>

static const struct pci_device_id ids[] = {
    INTEL_I915G_IDS(&g3), INTEL_I915GM_IDS(&g3), INTEL_I945G_IDS(&g3), INTEL_I945GM_IDS(&g3),
    INTEL_VLV_IDS(&g6), INTEL_PINEVIEW_IDS(&g3), INTEL_I965G_IDS(&g3), INTEL_G33_IDS(&g3),
    INTEL_I965GM_IDS(&g3), INTEL_GM45_IDS(&g3), INTEL_G45_IDS(&g3), INTEL_IRONLAKE_D_IDS(&g3),
    INTEL_IRONLAKE_M_IDS(&g3), INTEL_SNB_D_IDS(&g6), INTEL_SNB_M_IDS(&g6), INTEL_IVB_M_IDS(&g6),
    INTEL_IVB_D_IDS(&g6), INTEL_HSW_IDS(&g6), INTEL_BDW_IDS(&g8), INTEL_CHV_IDS(&gchv),
    INTEL_SKL_IDS(&g9), INTEL_BXT_IDS(&g9), INTEL_KBL_IDS(&g9), INTEL_CFL_IDS(&g9), INTEL_GLK_IDS(&g9),
    INTEL_CNL_IDS(&g9), INTEL_ICL_11_IDS(&g11), INTEL_EHL_IDS(&g11), INTEL_JSL_IDS(&g11),
    INTEL_TGL_12_IDS(&g11), INTEL_RKL_IDS(&g11), INTEL_ADLS_IDS(&g11), INTEL_ADLP_IDS(&g11),
    INTEL_ADLN_IDS(&g11), INTEL_RPLS_IDS(&g11), INTEL_RPLP_IDS(&g11),
};

/* the size GMCH says, by generation; 0: none (or gen3's, not ours to read) */
uint64_t istolen_size(int gen, uint16_t gmch)
{
    unsigned v;
    switch (gen) {
    case GEN6:
        return (uint64_t)((gmch >> SNB_GMCH_GMS_SHIFT) & SNB_GMCH_GMS_MASK) * MiB(32);
    case GEN8:
        return (uint64_t)((gmch >> BDW_GMCH_GMS_SHIFT) & BDW_GMCH_GMS_MASK) * MiB(32);
    case GEN9:
    case GEN11:                         /* (gen11's encoding is gen9's) */
        v = (gmch >> BDW_GMCH_GMS_SHIFT) & BDW_GMCH_GMS_MASK;
        return v < 0xF0 ? v * MiB(32) : (v - 0xF0) * MiB(4) + MiB(4);
    case CHV:
        v = (gmch >> SNB_GMCH_GMS_SHIFT) & SNB_GMCH_GMS_MASK;
        return v < 0x11 ? v * MiB(32) : v < 0x17 ? (v - 0x11) * MiB(4) + MiB(8) : (v - 0x17) * MiB(4) + MiB(36);
    }
    return 0;
}

int istolen_gen(uint16_t device)
{
    for (size_t i = 0; i < sizeof ids / sizeof ids[0]; i++)
        if (ids[i].device == device)
            return *(const int *)ids[i].data;
    return 0;
}

extern uint64_t intel_graphics_stolen_base, intel_graphics_stolen_size;   /* (kern/vm.c's) */

void istolen_find(struct vfiodev *dev)
{
    if (vfiodev_cfg_read(dev, 0, 2) != 0x8086 || vfiodev_cfg_read(dev, 0x0A, 2) != 0x0300)
        return;
    int gen = istolen_gen((uint16_t)vfiodev_cfg_read(dev, 2, 2));
    if (!gen || gen == GEN3)
        return;
    uint64_t base = vfiodev_cfg_read(dev, INTEL_BSM, 4) & INTEL_BSM_MASK;
    if (gen == GEN11)
        base = (vfiodev_cfg_read(dev, INTEL_GEN11_BSM_DW0, 4) & INTEL_BSM_MASK) |
               (uint64_t)vfiodev_cfg_read(dev, INTEL_GEN11_BSM_DW1, 4) << 32;
    uint64_t size = istolen_size(gen, (uint16_t)vfiodev_cfg_read(dev, SNB_GMCH_CTRL, 2));
    if (!base || !size)
        return;
    intel_graphics_stolen_base = base;
    intel_graphics_stolen_size = size;
    if (hc_getenv("GPU_VERBOSE"))
        fprintf(stderr, "drmhost: stolen memory %#llx, %llu MiB (gen code %d)\n", (unsigned long long)base,
                (unsigned long long)(size >> 20), gen);
}

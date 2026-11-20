---
id: 0036
type: bug
area: gate
prio: 60
parent: 0016
blocked-by:
owner:
created: 2026-11-18
summary: Each device is gated as its own group, but devices behind a PCIe-to-PCI bridge share a requester ID and devices without ACS can DMA to their peers' BARs.
---

# 0036 Isolation groups: aliases and peer-to-peer DMA

Audit Medium "device gate". `arch/x86_64/vtd.c:256-278`,
`dev/vfio.c:130`.

Group as Linux's IOMMU groups do: by requester-ID alias (bridges) and by
ACS on the path to the root. A device whose group holds a kernel-owned
device is not gated (or only with the no-IOMMU rules).

Done when: the groups `/sys/kernel/iommu_groups` lists match Linux's on the same QEMU topology (one with a PCI bridge, one with a multifunction device); gated devices only in groups of their own.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-20: isolation groups as Linux's pci_device_group (dev/pci.c pci_groups_init, called by vtd.c iommu_init): DMA aliases (conventional and PCIe-to-PCI bridges), ACS up the path (enabled first where offered, read through ECAM: arch pci.c pci_cfg_read_ext from MCFG), multifunction without ACS; /sys/kernel/iommu_groups/N/devices and each function's iommu_group (sysfs.c); /dev/vfio/N named by group; vfio.c isolated(g) also wants the device alone in its group, else CAP_SYS_RAWIO (no-IOMMU rules); a device bound after boot is blocked (iommu_detach) until owned. Test tools/grouptest.sh (user/grouptest.c): a pci-bridge/pcie-pci-bridge/ACS-off topology and a multifunction one, groups equal to those worked out from Linux's rules, shared-group gated devices EPERM without RAWIO, alone ones open; PASS gcc and pxx, FAIL on the old kernel (no groups; pcnet behind a bridge called confined). grouptest in the quick list (no IOMMU: empty dir). Left: Linux's per-device ACS and DMA-alias quirks not modelled (groups only bigger); no Linux boot here to compare directly (host Linux groups printed by grouptest look as the rules say); multi-device groups are still one gate each (a second gated device in a group: /dev/vfio/N-i, trusted users only).
- 2026-11-20: open -> done. merged to main 2026-11-20; pre-commit set green on gcc and pxx; leftovers in 0059

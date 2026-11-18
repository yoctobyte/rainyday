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

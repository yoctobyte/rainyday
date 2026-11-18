---
id: 0033
type: bug
area: gate
prio: 90
parent: 0016
blocked-by:
owner:
created: 2026-11-18
summary: With an IOMMU but no interrupt remapping, any driver user writes the MSI-X table or DMAs to 0xFEE00000: NMIs, INITs, any vector on any CPU.
---

# 0033 No forged interrupts from a driver process

Audit H10 (first half). `dev/vfio.c:783`, `:679-688`;
`arch/x86_64/vtd.c:507`.

- IOMMU without interrupt remapping is not "isolated": require
  `CAP_SYS_RAWIO`, as Linux's `allow_unsafe_interrupts=0`, and log the
  mode at boot.
- The MSI-X table and PBA pages are not mmap'able and not writable through
  the BAR region; the kernel programs them from `VFIO_DEVICE_SET_IRQS`.
- The device's MSI-X table offset and count checked against the BAR's
  size (`dev/vfio.c:325`).

Done when: 0039's tests: a driver writing its MSI-X table, or DMAing to the interrupt window, is refused or has no effect; QEMU q35 with intel-iommu, with and without intremap.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).

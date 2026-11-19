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
- 2026-11-18: The model (0053) adds a third hole: vtd.c gives an I/O APIC the DMAR does not name an entry with no source check (SVT 0), so any device raises that line's vector. Fix as Linux: no remapping then. And the MSI-X table: with remapping, writing it reaches only the device's own entries (a DMA to the interrupt window does as much), so hiding it is defence in depth; without remapping only trusted users drive devices.
- 2026-11-19: Fixed: vtd.c turns remapping on only if the DMAR names every I/O APIC (a known source per entry; iommu_irq_ioapic refuses an unknown one); iommu_irq_remapped(). vfio.c: a group needs CAP_SYS_RAWIO unless the IOMMU and remapping both confine the device (the boot line says which); the MSI-X table and PBA checked within a memory BAR at boot (else no MSI-X offered: the kernel wrote where the device said), and kept from pread/pwrite (all ones, writes dropped, as Linux). mmap of the table's page stays (Linux allows it with remapping; without, the driver is trusted anyway). Test: vfiotest (an owner without the cap per mode; the table read and written through the region); the unfixed kernel fails both, in every mode. The unnamed-I/O-APIC case is the model's (QEMU's DMAR always names it).
- 2026-11-19: open -> done.

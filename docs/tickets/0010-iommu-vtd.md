# 0010 IOMMU: Intel VT-d, optional

State: done (2026-11-14) on gcc; the pxx build waits for `clflush` in its inline assembler (asked).

Find the DMAR table (ACPI), set up remapping per device (domain per
driver process), fault reporting; one interface with a backend per arch
and a "none" backend. QEMU emulates it (`-device intel-iommu`). Interrupt
remapping can come later.

Done when: with QEMU's intel-iommu, a gated device can DMA only into its
owner's buffers (a test that points it elsewhere gets a fault logged, no
memory changed); without it, the gate falls back per the policy.

## Done

- `dev/iommu.h`: the interface (domains; map, unmap, flush; attach,
  detach); `arch/x86_64/vtd.c` the VT-d backend (unit IOMMU, pc);
  `intel_iommu=off` turns it off.
- DMAR's remapping units (segment 0) share one root table: the devices
  the kernel drives pass through untranslated; a gated device's context
  is absent (its DMA blocked) until a container owns it, then points at
  that container's domain (3- or 4-level tables, 4 KiB pages). Global
  invalidations; clflush of table lines for units that do not snoop.
  Faults by message interrupt, logged ("blocked a DMA write by ... at ...").
- VFIO type1 (`dev/vfio.c`): with an IOMMU the groups are `/dev/vfio/N`,
  any owner of the node may open one (no CAP_SYS_RAWIO: the device is
  confined), TYPE1/TYPE1v2 containers, `VFIO_IOMMU_GET_INFO`, `MAP_DMA`
  (the pages faulted in and held by a frame reference until unmapped, a
  device-write mapping only over writable memory), `UNMAP_DMA`.
- `user/vfiotest.c` on q35 with `-device intel-iommu`: the NVMe read
  through type1, then the device pointed at a page mapped read-only and
  at an unmapped address: the page unchanged, both writes logged as
  blocked. The 43 unit tests pass on q35 with the IOMMU on.

## Not yet

- Interrupt remapping (a gated device can still send any MSI), queued
  invalidation, page-selective invalidation, large pages in domains.
- RMRR regions (identity maps some devices need, USB controllers among
  them: 0011 may need it), units with device scopes treated precisely
  (they share the tables, which is correct but not minimal).
- AMD-Vi, ARM SMMU, RISC-V IOMMU backends.

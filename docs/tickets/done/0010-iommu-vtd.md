---
id: 0010
type: feature
area: gate
prio: 50
parent:
blocked-by:
owner: 
created: 2026-11-14
summary: Intel VT-d as the optional IOMMU behind the device gate, with interrupt remapping.
---

# 0010 IOMMU: Intel VT-d, optional

State: done (2026-11-14), gcc and pxx (pxx b3c5f711ea has `clflush`); interrupt remapping too.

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
- Interrupt remapping (2026-11-14): queued invalidation (the flushes go
  through it once on), an interrupt remapping table (vector = index, the
  requester id checked: SVT 1), every MSI the kernel or a gated device
  gets is in remappable format, and the I/O APICs' entries too (DMAR's
  I/O APIC scopes give their source ids). Compatibility format is then
  blocked (CFI off), and a refused interrupt is logged ("blocked an
  interrupt from ..."). `user/vfiotest` points the NVMe's DMA at
  0xFEE00000: the forged interrupt is refused. `tools/vfiotest.sh`
  (`IOMMU=ir`), `tools/usbtest.sh` (`IOMMU=ir`) and `tools/units.sh` run
  with it; the 43 unit tests pass with it on, kernel built by gcc and pxx.
  A freed vector's entry is cleared (its old source refused).
  QEMU caveats: it never sets CFIS (so the CFI write is not waited for),
  passes compatibility-format interrupts whatever CFI says, and its NVMe's
  forged writes carry no requester id (logged as source ffff, reason 0x21).

## Not yet

- Page-selective invalidation, large pages in domains.
- RMRR regions (identity maps some devices need, USB controllers among
  them: 0011 may need it), units with device scopes treated precisely
  (they share the tables, which is correct but not minimal).
- AMD-Vi, ARM SMMU, RISC-V IOMMU backends.

## Log

- 2026-11-18: moved into the ticket folders (status was the State line above).

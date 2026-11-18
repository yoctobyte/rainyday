---
id: 0039
type: feature
area: gate
prio: 75
parent: 0016
blocked-by:
owner:
created: 2026-11-18
summary: A test driver that behaves as a compromised one would, and checks that every wall holds: kernel memory, other devices, interrupts, other processes, the filesystem, in each of the gate's modes.
---

# 0039 Hostile-driver tests: the gate's promise, checked per mode

The selling point made checkable. `user/` or `drivers/test`: a driver
process that, after `confine_become`, tries every escape the audit (and
0033-0037) know of:

- DMA outside its mapped buffers (with an IOMMU: faults are reported, the
  kernel lives; without: refused unless trusted);
- MSI-X table writes, DMA to the interrupt window;
- BAR mremap, config writes to kept bits;
- open, ptrace, kill, mount, other devices' nodes;
- after its death, the device is quiet (bus master off, reset).

Run under QEMU in each mode: q35 + intel-iommu with intremap, without
intremap, no IOMMU trusted, no IOMMU strict.

Done when: the test in the regression for each mode, all walls holding, gcc and pxx kernels.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).

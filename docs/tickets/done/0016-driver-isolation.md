---
id: 0016
type: umbrella
area: gate
prio: 90
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: A driver process, compromised or buggy, cannot reach beyond its device: not kernel memory, not other devices, not other processes, under each of the gate's three modes.
---

# 0016 Driver isolation: the walls around userland drivers

`docs/userland-drivers.md` promises, per mode:

| mode | promise |
|---|---|
| IOMMU (+ interrupt remapping) | any driver user; the device reaches only that process's DMA buffers |
| no IOMMU, trusted driver users | as an in-kernel driver, plus crash isolation |
| no IOMMU, strict | no DMA drivers |

The audit (docs/security-audit-2026-11-18.md: H10, C7, and Medium "device gate") found the promise
broken at the edges: interrupts forgeable without interrupt remapping,
BAR addresses trusted, config bits passed through, alias groups ignored,
and a confinement that is weaker than documented. The children fix those
and, in 0039, turn the table above into tests.

Done when: the children are done, and 0039's hostile-driver tests pass in every mode QEMU can give (with and without an IOMMU, with and without interrupt remapping).

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-26: open -> done. every child done (0033-0039, 0056): the gate's walls, each with a test; hostile devices parsed safely (0038).

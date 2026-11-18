---
id: 0056
type: bug
area: gate
prio: 80
parent: 0016
blocked-by:
owner:
created: 2026-11-18
summary: a page mapped for DMA is copied on write after fork: the device keeps writing the child's copy
---

# 0056 DMA-mapped pages and fork

Found reading vfio.c for the gate model (0053). MAP_DMA holds the frame
(frame_ref) but the frame is still an ordinary private page. After a
fork, uvm_copy shares it write-protected; the parent's first write copies
it (uvm_fault: refs > 1), so the parent goes on with a new page while the
device reads and writes the old one, now the child's. Without a fork the
same happens on any write fault that finds the DMA reference
(frame_refs(old) == 2 with one PTE): mprotect read-only then writable.
Linux: pages pinned for DMA are copied eagerly for the child at fork
(page_maybe_dma_pinned), and the parent keeps the pinned one.

Same user, so not a wall between users; but the driver's memory and its
device's diverge silently, and a child that drops privileges keeps a page
the device writes. Fix: a pin count on the frame (separate from refs);
fork copies pinned private pages for the child; a write fault on a page
whose only other references are pins keeps it.

Done when: user/dmaforktest (a driver maps a page, forks, writes it; the device (vfiodev_test, edu DMA) sees the parent's write) passes with intel-iommu.

## Log

- 2026-11-18: opened.

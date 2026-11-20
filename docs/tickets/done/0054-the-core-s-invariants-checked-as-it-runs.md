---
id: 0054
type: feature
area: mm
prio: 85
parent: 0051
blocked-by:
owner:
created: 2026-11-18
summary: a debug build that checks the core's invariants on every call: regions sorted and apart, frame counts equal to the PTEs, DMA maps inside their owner; every test then checks them
---

# 0054 The core's invariants, checked as it runs

A unit (config: CONFIG_INVARIANTS, a whole file, as docs/design.md
wants) that checks, at each system call's end and each fault's:
- each process's regions: sorted, apart, in the user half, page-aligned
- each frame's count == the page-table entries pointing at it (+ the
  page cache's own) -- the count that 0018 had wrap
- each gate's DMA maps inside its owner's memory; nothing mapped for a
  driver that is gone
- the descriptor tables: every file's count == its references
A broken invariant panics with what broke (a debug build: that is what
it is for). Too slow to keep on; on for regress's units section.

Done when: the units and the gate tests pass with it on, both kernels;
an invariant broken on purpose is caught.

## Log

- 2026-11-18: opened.
- 2026-11-20: mm/invariants.c (unit CONFIG_INVARIANTS, pc profile; invariants=N on the command line): every Nth return to user mode, the whole core: pmm (free list and frames without users the same, each once; pins <= users; the list itself walked every 1024th), each address space's regions (vma_audit: list and tree, sorted, apart, aligned, user half, the heap one of them), each mapped user page inside a region, writable only where it is, no user access in PROT_NONE, on RAM unless VMA_IO; each frame's users >= its PTEs; the gate (vfio_audit, iommu_context_is: a gated device blocked or on its container's domain; each page a domain maps pinned); each descriptor's file alive, refs >= descriptors; mm and fd tables >= their processes. At every return: the returning process's regions (<= 512) and descriptors. At least, not equal: page cache, sleeping calls, fds in flight are not all listed; fewer is the use-after-free direction. Cost 1-4 ms a full check; the quick list at invariants=50 74/74 on gcc and pxx (~2x the time). Planted, each caught: the heap freed (the review's bug), fork sharing a page without a ref, dup without a ref, a container unset without detach, a DMA map without a pin. regress: units with invariants=50. vma.check=1 now shares vma_audit (settled=0: a new heap is empty before it is mm->heap). Found on the way: user pages are never NX (0061).
- 2026-11-20: open -> done. done: units (74/74) and the gate tests (vfio none/1/ir, usb ir, rumpnic IOMMU) pass with it on, gcc and pxx; five planted bugs caught

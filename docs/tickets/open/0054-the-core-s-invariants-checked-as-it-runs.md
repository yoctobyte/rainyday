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

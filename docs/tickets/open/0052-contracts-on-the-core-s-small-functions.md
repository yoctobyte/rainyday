---
id: 0052
type: feature
area: security
prio: 70
parent: 0051
blocked-by:
owner:
created: 2026-11-18
summary: machine-checked contracts (CBMC or Frama-C) on the isolation core's small functions: no overflow, no UB, the stated contract, for every input
---

# 0052 Contracts on the core's small functions

Candidates: user_range, uvm_strncpy, uvm_range_ok, the select bit sets,
frame_ref/frame_free, split_at/uvm_remove's range arithmetic, the gate's
BAR and DMA-range checks, the IOMMU page-table walk. Each gets a contract
(pre/post, frame conditions) and is proven free of overflow and UB.

Tools: CBMC (bounded, C as it is; harnesses per function) or Frama-C/WP
(ACSL contracts, unbounded). Neither is on plexus; installing needs the
owner (sudo) or a container. Start with CBMC: it needs no annotations
in the kernel's code, only a harness beside it.

Done when: tools/prove.sh runs the harnesses; each function listed in
docs/assurance.md with its contract and the tool's verdict.

## Log

- 2026-11-18: opened.

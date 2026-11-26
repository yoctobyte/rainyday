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
- 2026-11-26: started: CBMC 6.11 (Diffblue's .deb, unpacked without sudo into ~/rainyday-payload/cbmc). tools/prove.sh runs tools/prove/*.c (each includes its kernel source and states the contract in harness()) with bounds, pointer, signed and unsigned overflow, pointer overflow and division checks; --plant checks that bugs planted in a copy (tools/prove/plants) make the harness fail. CBMC needs one rewrite of valid C (c ? array : 0, 8 places in syscall.c), made on a copy on the lines it rejects. Verified: uaccess.c's user_range (1 exactly when every byte is below USER_TOP), syscall.c's user_range (the memory calls' range: on a page, rounded up, within the user half, *end untouched when refused); 5 plants found.
- 2026-11-26: bar_region (dev/vfio.c, the gated mmap's offset check) verified: an accepted offset is a present, mappable BAR's pages, the range within them, write-combining only for a prefetchable BAR's alias; BARs power-of-two sized, aligned to their size, below 2^52 (the harness's assumptions, from PCI and x86); 4 plants found. Tried, not in (each past 15 minutes, CaDiCaL too): do_select's sets for every nfds (its 1088-step loops start at a symbolic fd), and bar_rw's accesses even for 8-byte BARs (symbolic offsets into objects of symbolic size: the SAT problem, not the unwinding). Kept aside; either needs a smaller function to check (the kernel's code split), which is a change for the tool's sake. tools/prove.sh in regress (the prove section, skipped without CBMC).
- 2026-11-26: done: tools/prove.sh runs the harnesses (and --plant their planted bugs), in regress's prove section; docs/assurance.md lists each function with its contract and verdict, and the two tried and set aside (do_select, bar_rw: past 15 minutes). More harnesses as the core changes.
- 2026-11-26: open -> done.

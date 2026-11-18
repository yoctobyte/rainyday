---
id: 0018
type: bug
area: mm
prio: 95
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: Frame refs are 16 bits and never saturate: map one page 65,536 times, one munmap frees a page still mapped.
---

# 0018 Frame reference counts cannot overflow

Audit C3. `mm/pmm.c:19` (`uint16_t *refs`), `:74` (`refs[...]++`), and
the bulk refs (`arch_bulk_refs`, also 16 bits). No `max_map_count`.

Fix: 32-bit counts (memory: 4 bytes per frame), a check in `frame_ref`
that refuses (or panics) near the top rather than wrapping, and a limit on
regions per process (Linux: 65530, `vm.max_map_count`).

Done when: `user/reftest.c` maps one memfd page 70,000 times (or until the map limit says no), unmaps them, and the system stays sound (the memtest suite after it passes); gcc and pxx.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).

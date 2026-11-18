---
id: 0019
type: bug
area: mm
prio: 95
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: brk grows past USER_TOP into the kernel half; mremap/munmap/mincore wrap their range checks; page-table walkers descend through 2 MiB entries.
---

# 0019 One checked user range for every memory call

Audit C4, C5, Medium mincore and `MAP_FIXED_NOREPLACE`. Root cause 3.

- `user_range(addr, len, &end)`: page-aligned as asked, `len` not 0,
  no wrap, `end <= USER_TOP`. Used by mmap, munmap, mremap (old and new),
  mprotect, madvise, mincore, msync, mlock, brk, and everything in
  `mm/vma.c` that takes `lo, hi`.
- `brk` capped below `mmap_base` and `USER_TOP` (`syscall.c:1026`).
- `vm_next`/`walk` (`arch/x86_64/vm.c`) stop at `USER_TOP` and never treat
  a `PTE_PS` entry as a table.
- `MAP_FIXED_NOREPLACE` (`mm/uvm.c:340`) checks the range by regions, not
  page by page.

Done when: `user/rangetest.c`: brk past USER_TOP, mremap with a wrapping old_size, munmap/mincore/madvise with wrapping lengths all fail with EINVAL/ENOMEM, and nothing outside the range moves; gcc and pxx.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).

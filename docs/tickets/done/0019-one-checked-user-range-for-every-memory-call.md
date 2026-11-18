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
- 2026-11-18: open -> working. claimed by rainyday
- 2026-11-18: fixed: user_range(addr, len, &end) in syscall.c (page-aligned, rounded without wrapping, inside the user half) for munmap, mprotect, msync, mincore, mremap's old range, mlock; brk refuses an address past the user half (its end rounded to 0 and the heap was dropped: the old kernel segfaults the test); uvm_remove/split/protect/discard refuse a range out of order or past USER_TOP (a second line); walk() in a program's space stops at USER_TOP, and walk/vm_next never take a PTE_PS entry for a table (the kernel half's own ioremap/vmalloc walks stay allowed); MAP_FIXED_NOREPLACE checks regions, not pages. madvise, mseal, mbind, set_mempolicy_home_node already checked their wraps. user/rangetest.c (quick list): ok on Linux, gcc and pxx; segfaults on the old kernel. Units 57/57 at -smp 4, make test/test-sh both, esp32-hello, Alpine from disk (pxx).
- 2026-11-18: working -> done.

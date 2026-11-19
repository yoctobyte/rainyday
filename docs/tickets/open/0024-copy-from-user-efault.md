---
id: 0024
type: feature
area: arch
prio: 80
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: User memory is dereferenced in place, so a fault kills the process mid-syscall (leaking state) and values are read twice; copy helpers with an exception table fix both and allow SMAP.
---

# 0024 copy_from_user and copy_to_user: a bad pointer is EFAULT

Audit root cause 1, Medium "mid-syscall kill", recvmsg's iovec and
`si_code` re-reads.

- `copy_from_user`, `copy_to_user`, `strncpy_from_user`, `get_user`,
  `put_user`: an exception table in `entry.S`/`cpu.c`, so a fault in them
  returns `-EFAULT` instead of `proc_kill_self` (`arch/x86_64/cpu.c:211`).
- Every syscall copies its arguments in once, works on the copy, copies
  results out. Mechanical, file by file; `uvm_range_ok` stays as the fast
  pre-check.
- With every access going through the helpers, SMAP can be turned on
  (`stac`/`clac` in them): 0030.
- pxx must assemble `stac`/`clac` and the exception table section; file
  in pxx what it lacks.

Done when: a kernel fault on a user pointer outside the helpers panics in a debug build (so none is left); `user/efaulttest.c` passes bad, read-only and racing-unmapped buffers to each syscall family and gets EFAULT, never a kill; Linux, gcc and pxx.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-19: pxx (2026-11-19): stac/clac being added to pxx; __ex_table works in .S files (.section __ex_table), not in inline asm. Decision: the user copies are a .S file, so only stac/clac is needed.
- 2026-11-19: pxx latest-d964010224 has stac/clac (.S and inline); a .S __ex_table assembles byte-identical to gas (pxx test/gas_frontend_extable.S).

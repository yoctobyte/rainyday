---
id: 0017
type: bug
area: mm
prio: 95
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: mprotect adds PROT_WRITE/PROT_EXEC to a read-only shared file mapping (any user writes /etc/passwd); mremap grows device regions over all of RAM.
---

# 0017 A mapping never gets more than its file allows

Audit C1 (**reproduced**: uid 1000 rewrote a root-owned 0644 file), C7,
and Medium `F_ADD_SEALS`.

- `uvm_protect` (`mm/vma.c:342`) sets `v->prot` with no check; the
  file's open mode, the mount's noexec/ro, seals and `SHM_RDONLY` are
  checked only in `sys_mmap` (`syscall.c:1073`). Record the most a region
  may ever have (`VMA_MAYWRITE`, `VMA_MAYEXEC`, set where it is made:
  mmap, shmat, exec) and refuse more in mprotect, as Linux's `VM_MAY*`.
- `sys_mremap` (`syscall.c:1270`, `:1292`) grows a `VMA_IO` region in
  place or moves it with its flags; `uvm_fault` maps `off + N` with no
  end. Refuse growing `VMA_IO` (Linux: `VM_DONTEXPAND`), and bound the
  fault by the device's length.
- `F_ADD_SEALS` with `F_SEAL_WRITE` while a writable shared mapping
  exists: `-EBUSY`.
- `fb_mmap`, `vfio_dev_mmap` ignore the fd's access mode.

Done when: `user/mprottest.c`: as uid 1000, mprotect RW on a read-only shared map of a root file fails (EACCES), so does PROT_EXEC on noexec, writing a sealed memfd, and mremap growth of /dev/fb0; Linux, gcc and pxx kernels.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-18: open -> working. claimed by rainyday
- 2026-11-18: fixed: VMA_NOWRITE/VMA_NOEXEC set at mmap (fd mode, seals, noexec mount), shmat (SHM_RDONLY) and device maps (fd mode); uvm_protect refuses more (EACCES); mremap does not grow VMA_IO (EFAULT, as Linux's VM_DONTEXPAND); F_SEAL_WRITE is EBUSY while a shared map could write (Linux's rule). user/mprottest.c: ok on Linux (as a user), gcc and pxx (units, and an ISO boot with /dev/fb0); tests/security/mprotect-write.c: not reproduced. Full units 51/51 at -smp 4 and make test/test-sh, both kernels.
- 2026-11-18: working -> done.

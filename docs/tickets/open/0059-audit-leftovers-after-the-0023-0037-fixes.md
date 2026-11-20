---
id: 0059
type: hardening
area: security
prio: 40
parent: 0015
blocked-by:
owner:
created: 2026-11-20
summary: smaller things the fixing agents saw outside their tickets, not yet done
---

# 0059 audit leftovers after the 0023-0037 fixes

The agents fixing 0023-0037 (2026-11-20) listed what they saw outside their
scope. The cheap ones were done at the merge (0031's log). These are left,
each small, none known to be exploitable as is:

- ~~/proc access checks use the real ids where Linux uses fsuid~~ done.
- ~~protected_fifos / protected_regular~~ done.
- ~~TIOCSPGRP from a background process: no SIGTTOU; TIOCSCTTY: no read check~~ done.
- ext2/4: extent writes against a concurrent truncate (the lock is dropped
  while a block reads); blocks claimed twice and bitmap/count mismatches
  are not cross-checked (0028 checks each structure alone).
- rumpnic's threads keep the root they had before confine_become (0037);
  harmless while the root is the empty one, but they should follow.
- VFIO: MSI-X table not restored after an owner-triggered FLR; Device
  Control / Link Control fields not virtualised beyond FLR (0035).
- A read-only region with a DMA-pinned page: mprotect to writable then a
  write fault (0056's shared_frame path) — check it copies correctly.
- mincore walks page by page (slow on huge ranges, not a security issue).
- Symlink nesting is 8 (Linux 40 in all, nested less): kept, by choice.
- ext2_mount failure paths: checked 2026-11-20, no leak (the block cache
  is one global pool; f freed on each path) — struck.

Done when: each item fixed with a test, or rejected here with a reason.

## Log

- 2026-11-20: opened.
- 2026-11-20: /proc/<pid> files check the caller's fsuid/fsgid (ptrace_may_access_fs; ptrace, process_vm_*, pidfd_getfd keep the real ids, as Linux's FSCREDS/REALCREDS). protected_fifos and protected_regular (1, as systemd sets them; 0-2 in /proc/sys/fs): O_CREAT without O_EXCL of another's file or FIFO in a sticky world-writable directory is EACCES (cred.c may_create_in_sticky; fsperm 'sticky'). A background job's TIOCSPGRP, TCSETS*, TCFLSH: SIGTTOU (EINTR) unless ignored or blocked, EIO from an orphaned group (tty.c bg_change); TIOCSCTTY through a write-only descriptor EPERM without CAP_SYS_ADMIN (ttyperm 'background', passes on Linux too). Since /proc/<pid> is root's while not dumpable, a process may still search its own fd directory (procfs_own_fd_dir, as proc_fd_permission): fsperm's proc case caught that.
- 2026-11-20: VFIO: Device Control's Max Payload Size, Max Read Request Size and Phantom Functions are virtual for the owner (as vfio-pci): writes reach a copy, the device keeps the kernel's, and an FLR puts the kernel's back (vfio.c DEVCTL_KEPT; vfiotest, fails on the old kernel). MSI-X after an owner FLR: as designed, the reset turns the device's interrupts off first, as VFIO_DEVICE_RESET does; the owner sets them again (struck). ext2/4: a file's block map is one caller's at a time (ilock: read, write, truncate, punch, getpage, writeback), so a block looked up before a sleep is not freed and reused meanwhile; by review (no test makes the loop device sleep at the right moment); ext-hostile ok on gcc and pxx. A read-only region with a pinned page: checked, safe (a device write needs a writable region, made the process's own first; a read-only pin is mapped read-only in the IOMMU). rumpnic's threads keeping the old root: Linux's behaviour too (unshare(CLONE_NEWNS) moves only the caller); they are behind the seccomp filter with no open, openat, exec or chdir, so only newfstatat path lookups remain: rejected. Left: mincore page by page (speed), cross-checks of blocks shared between files (logical damage only; for 0057's user-space ext).

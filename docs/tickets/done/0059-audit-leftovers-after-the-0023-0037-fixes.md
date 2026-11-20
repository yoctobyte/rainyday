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
scope. The cheap ones were done at the merge (0031's log); these were
left, and each is now fixed with a test or rejected with a reason (Log):

- /proc checks by fsuid: fixed (fsperm, accesstest).
- protected_fifos / protected_regular: fixed (fsperm 'sticky').
- TIOCSPGRP/TCSETS* SIGTTOU, TIOCSCTTY read check: fixed (ttyperm).
- ext2/4 block map freed under a sleeping write: fixed, inode lock
  (user/extrace through nbd; fails on eb028f9).
- ext2/4 file blocks on the system zone (bitmaps, inode tables, sb/gdt
  copies): fixed, block_validity (ext-hostile r-zone-*).
- ext2/4 blocks shared between two files: rejected (Log).
- rumpnic threads keep the old root: rejected (Linux's behaviour; Log).
- VFIO Device Control MPS/MRRS/phantom: fixed, virtual (vfiotest);
  MSI-X after an owner FLR: as designed (Log).
- Read-only region with a pinned page: checked, safe (Log).
- mincore page by page under the big lock: fixed (mincoretest).
- Symlink nesting 8: kept, by choice.
- ext2_mount failure leak: checked, none.

Done when: each item fixed with a test, or rejected here with a reason.

## Log

- 2026-11-20: opened.
- 2026-11-20: /proc/<pid> files check the caller's fsuid/fsgid (ptrace_may_access_fs; ptrace, process_vm_*, pidfd_getfd keep the real ids, as Linux's FSCREDS/REALCREDS). protected_fifos and protected_regular (1, as systemd sets them; 0-2 in /proc/sys/fs): O_CREAT without O_EXCL of another's file or FIFO in a sticky world-writable directory is EACCES (cred.c may_create_in_sticky; fsperm 'sticky'). A background job's TIOCSPGRP, TCSETS*, TCFLSH: SIGTTOU (EINTR) unless ignored or blocked, EIO from an orphaned group (tty.c bg_change); TIOCSCTTY through a write-only descriptor EPERM without CAP_SYS_ADMIN (ttyperm 'background', passes on Linux too). Since /proc/<pid> is root's while not dumpable, a process may still search its own fd directory (procfs_own_fd_dir, as proc_fd_permission): fsperm's proc case caught that.
- 2026-11-20: VFIO: Device Control's Max Payload Size, Max Read Request Size and Phantom Functions are virtual for the owner (as vfio-pci): writes reach a copy, the device keeps the kernel's, and an FLR puts the kernel's back (vfio.c DEVCTL_KEPT; vfiotest, fails on the old kernel). MSI-X after an owner FLR: as designed, the reset turns the device's interrupts off first, as VFIO_DEVICE_RESET does; the owner sets them again (struck). ext2/4: a file's block map is one caller's at a time (ilock: read, write, truncate, punch, getpage, writeback), so a block looked up before a sleep is not freed and reused meanwhile; by review (no test makes the loop device sleep at the right moment); ext-hostile ok on gcc and pxx. A read-only region with a pinned page: checked, safe (a device write needs a writable region, made the process's own first; a read-only pin is mapped read-only in the IOMMU). rumpnic's threads keeping the old root: Linux's behaviour too (unshare(CLONE_NEWNS) moves only the caller); they are behind the seccomp filter with no open, openat, exec or chdir, so only newfstatat path lookups remain: rejected. Left: mincore page by page (speed), cross-checks of blocks shared between files (logical damage only; for 0057's user-space ext).
- 2026-11-20: Tests for what was left: ext2/4's inode lock now has user/extrace (in tools/ext-hostile.sh): an ext2 image served through /dev/nbd0 by a thread that holds back the read a partial write needs; meanwhile a truncate frees the file's blocks and a new file fills the disk. On eb028f9 (no lock) the truncate frees 41 blocks during the hold and the new file reads back zeros where the held write landed; now the truncate waits and the file is intact (gcc, pxx). The system zone (ext4's block_validity): every group's superblock/descriptor copies, bitmaps and inode table, sorted at mount; a file's data, extent, indirect or xattr block there is EUCLEAN, and allocation and freeing skip it, so a crafted image cannot hand a writer an inode table (another file made set-uid) or a bitmap (blocks given out twice); ext-hostile r-zone-ext-itable, r-zone-direct-bitmap, r-zone-ind-itable fail on the old kernel and pass now. mincore: page tables not there are stepped over (uvm_next; the no-MMU build walks regions) and the CPU is given up every 1M pages; user/mincoretest (quick list): over 256 GiB mapped and untouched, another process's system calls ran at 0.4% of their rate for 1.2 s on the old kernel, 81-91% now. Blocks shared between two files: rejected. Finding them is a whole-disk scan (fsck's); Linux does not do it at runtime either; the damage stays in the files of the damaged image, kernel memory is safe (0028), and the harmful case, a file block on metadata, is the system zone above. A free block the bitmap marks used, or the reverse, is the same kind (allocation never hands out the system zone). grouptest (bridge, multifunction) passes.
- 2026-11-20: open -> done. every item fixed with a test or rejected with a reason

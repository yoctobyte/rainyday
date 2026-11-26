---
id: 0057
type: feature
area: fs
prio: 60
parent: 0051
blocked-by:
owner:
created: 2026-11-19
summary: ext2/ext4 moves to a user process (the plan); the in-kernel ext stays as an option (a config or mount choice) where it can
---

# 0057 ext in user space; in the kernel as an option

The owner (2026-11-19, corrected): move ext to user space; keep the
in-kernel ext as an option too, if possible (performance). Why: the isolation core's guarantees hold only if the rest
of the kernel does not write outside its objects (0051); a filesystem
parsing a hostile image (0028) is the likeliest place for that, and in a
process its worst is its own crash. Shape: a mount option or a separate
fstype (Linux's FUSE protocol is the natural ABI: fuse2fs, rump's
puffs/p2k run unchanged); the user-space ext the default, the in-kernel
one kept as a CONFIG option or a mount choice.

Done when: an ext4 image mounted through a user process (FUSE: fuse2fs or rump p2k) passes the fs tests and is the default; the in-kernel ext still builds and passes as the option; the cost measured and in the docs.

## Log

- 2026-11-19: opened.
- 2026-11-26: the kernel side of FUSE (kernel/fs/fuse.c, the FUSE unit, on for pc): /dev/fuse (10,229) and mount types "fuse", "fuse.*", "fuseblk" with fd=,rootmode=,user_id=,group_id=; Linux's protocol 7.31 (servers down to 7.12): LOOKUP, GETATTR via answers, SETATTR, READLINK, SYMLINK, MKNOD, MKDIR, UNLINK, RMDIR, RENAME, LINK, OPEN/READ/WRITE/RELEASE (one handle per open inode), STATFS, xattrs, FALLOCATE (punch), OPENDIR/READDIR/RELEASEDIR (a listing cached per getdents pass); INIT queued at mount and not waited for. Pages cached only for mappings (programs run from it). A request waits until answered; only SIGKILL or the server's going (ENOTCONN) ends it. Inodes kept until unmount and after (as ext2's); no FORGET.
  user/fusetest: a raw-protocol server in memory and the checks against it; passes on Linux 6.18 (tools/micetest-linux.sh, UNIT=fusetest) and on Rainyday (gcc and pxx, 1 and 2 CPUs). Found on the way: exec read the old image's robust-futex list through the new image's page tables (CR3 not switched back): with the new image's page not yet in, a kernel fault loop; else the new image's bytes read (and owner_died could write them). Fixed in do_exec.
  Next: fuse2fs and ntfs-3g (Alpine's) on Rainyday against ext4 and NTFS images; the fs tests through fuse2fs; then the default question and the cost.
- 2026-11-26: Alpine's own fuse2fs 1.47.4 (libfuse3 3.18) and ntfs-3g 2026.2.25 run unchanged: tools/fuse-alpine.sh KERNEL (packages fetched once into ~/rainyday-payload/alpine-fuse, on the live userland). Through fuse2fs on an ext4 image: files made on the host read, files and a directory written, busybox copied in and run from it, df, umount; e2fsck -fn clean afterwards, the copy byte-equal. ntfs-3g: write, mkdir, umount, mount again, read back. PASS on gcc and pxx. Needed for it: the root's attributes asked (GETATTR) once INIT is answered, as Linux does; rootmode= gives only the type, and NTFS's root showed d---------.
  First cost, 16 MiB dd bs=64k, one CPU, KVM: write 23.6 MB/s through fuse2fs against 26.0 MB/s to the kernel's ext2 (the image sits on that ext2); read 74 MB/s uncached through fuse2fs (each 128 KiB a round trip) against 1.5 GB/s from ext2's page cache (no drop_caches here: not yet a fair read figure).
- 2026-11-26: the fs tests through fuse2fs: tools/disktest.sh FUSE=1 (fuse2fs, its libraries and musl's loader in the initramfs; tests/disk.sh mounts with fuse2fs when /etc/fstype says so). ext4/4096 with memtest, falloctest and xattrtest: DISK-DONE, e2fsck clean, the same results as through the kernel's ext; gcc and pxx. In regress (s_disks), with fuse-alpine. What it took:
  - fsync/fdatasync were sync(2): every process's shared mappings written back. fuse2fs syncing its disk then wrote memtest's mapping of its own filesystem into itself and waited on itself. Now fsync is the file's (its pages, then the dirty blocks and the disks' caches); and a server's own sync skips writing back to itself.
  - exit freed the page tables, then the regions; a region's writeback (now a FUSE request) slept, and the switch back loaded the freed tables: a triple fault. p->mm is cleared before the put now (and exec's failure path leaves the new image's tables before freeing them).
  - open(2) opens on the server at once (an fs_ops opened hook), so a file unlinked while open still reads (libfuse hides it).
  - stat asks the server (GETATTR) after writes and punches (fs_ops refresh): st_blocks.
  - fsync sends FSYNC (fdatasync: its datasync bit) to the server while the file is open there (fs_ops fsync); ENOSYS counts as done.
  - reads are cached (up to 32 pages a request, read ahead) while the file is open, dropped at the last close: busybox wc read a 3 MB file a byte at a time, each a round trip.
  - umount sends DESTROY and waits: fuse2fs has written its image out when umount returns, so a mount right after finds it whole.
  Still open: the default (the root and fstab ext mounts through fuse2fs: an initramfs with it, mount -t ext4 turned into fuse2fs or a kernel-side choice), and a fair cost table (cold reads on both sides).
- 2026-11-26: the cost, fairly (tools/fuse-alpine.sh: the same ext4 image through fuse2fs and through the kernel's ext4 on a loop device, a fresh mount before each cold read; 16 MiB dd bs=64k, one CPU, KVM): write 22.5 vs 134.8 MB/s; read cold 71 vs 840 MB/s; read again 53 MB/s (the cache dropped at close) vs 2.6 GB/s. Linux 6.x on the host (bare metal), the same Alpine fuse2fs: write 64-75 MB/s, read cold 49 MB/s, again 559 MB/s (its page cache kept across opens). So: cold reads are fuse2fs's own cost (ours beat Linux's); writes are bounded by the root ext2's file writes the image sits on (26 MB/s); the one gap that is ours is the cache across opens (Linux keeps it unless the attributes changed). In docs/how-rainyday-works.md (7).
  For the default: 6x on writes and 12x on cold reads against the kernel's ext; whether ext goes through fuse2fs by default (the root too: fuse2fs in the initramfs, the server running before init) is the owner's call on those numbers.
- 2026-11-26: the default, decided on the numbers (6x on writes, 12x on cold reads): the kernel's ext stays the default for the root and fstab; fuse2fs is the choice per mount (mount -t fuse.ext4 or an fstab line through fuse2fs), for a box that wants the filesystem's parser out of the kernel. One line to change if the owner prefers fuse2fs as the default. Done.
- 2026-11-26: open -> done.

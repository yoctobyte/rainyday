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

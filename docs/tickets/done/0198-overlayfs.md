---
id: 0198
type: feature
area: fs
prio: 50
parent: 
blocked-by:
owner: rainyday-2
created: 2026-12-23
summary: no overlayfs: podman and Docker copy whole images (podman's vfs driver) instead of stacking layers
---

# 0198 overlayfs

podman works with its vfs storage driver (0191), which copies every layer
for every container: slow and large with real images. Its default, and
Docker's, is overlayfs (lowerdir, upperdir, workdir: copy up on write,
whiteouts, opaque directories).

Done when: mount -t overlay with several lower directories passes a unit
(copy up, whiteout, rename, an unlinked open file), and podman runs with
STORAGE_DRIVER=overlay.

## Log

- 2026-12-23: opened, from 0191's podman check.
- 2026-12-23: open -> working. taken by rainyday-2, on branch night
- 2026-12-24: kernel/fs/overlay.c (CONFIG_OVERLAY, on where FUSE is). Any
  number of lower layers up to 500, with or without an upper; whiteouts and
  opaque directories in Linux's format; copy-up whole, in the work
  directory, holes, attributes and ACLs with it; userxattr; `lowerdir+` by
  fsconfig. An overlay inode reads and maps its real file's pages, so
  nothing is cached twice.
  user/overlaytest.c on tmpfs and ext2: the unit list 153/153 (gcc), pxx and
  clang 6/6, i686 10/10 (tmpfs only there); the other ports build, not run.
  Not compared with Linux: the unit has not been run there (this machine
  allows no unprivileged user namespace).
- 2026-12-24: podman, STORAGE_DRIVER=overlay (tools/netnscheck-guest.sh, 31
  checks): run, commit, a second layer over it, a removed file and directory,
  diff, rm, rmi, nothing left mounted. It needed one thing outside: openat2's
  RESOLVE_NO_XDEV let the last name be a mount point with
  O_PATH|O_NOFOLLOW, which is how podman asks whether its directory is
  mounted already: it bound it anew each time.
- Left as Linux's defaults have it, other values EINVAL: redirect_dir
  (renaming a lower layer's directory: EXDEV, mv copies), metacopy, index,
  nfs_export. Different from Linux: a file opened for reading before its
  copy-up goes on with the copy; an overlay unmounted lazily while still in
  use keeps its layers in memory until the reboot. Docker itself not tried.
- 2026-12-24: working -> done. all of its done-when holds

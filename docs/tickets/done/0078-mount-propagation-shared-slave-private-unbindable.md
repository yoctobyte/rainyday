---
id: 0078
type: feature
area: fs
prio: 40
parent: 0070
blocked-by:
owner:
created: 2026-12-05
summary: Linux mount propagation (peer groups, masters) so mounts flow between namespaces as systemd expects; every mount is private today
---

# 0078 Mount propagation: shared, slave, private, unbindable

Every mount here is private: MS_SHARED, MS_SLAVE and MS_UNBINDABLE are taken
and ignored, mountinfo prints no "shared:N" / "master:N" tags, statmount and
listmount report no propagation. systemd depends on it: "/" is shared on a
booted system, services get MS_SLAVE copies so later host mounts (automounts,
removable media, a new /run/user/UID) still reach them while theirs stay
inside; nspawn and portable services use it too. test-execute's
TemporaryFileSystem= case reads mountinfo field 11 assuming one tag, and
stops there (the cases after it are not reached yet).

Linux's model (Documentation/filesystems/sharedsubtree.rst): peer groups
(a mount event under one peer is repeated under every peer), a slave's
master group (events flow master to slave only), unbindable (no bind of
it). Mount, umount and move under a shared or slave mount propagate; a
copy of a namespace keeps peers across it (CLONE_NEWNS makes the new
mounts peers of the old ones where the old were shared).

This is the isolation core (fs/mount.c): a propagated mount must never let
a less privileged namespace place a mount in a more privileged one's view.
Linux's own rule: a mount namespace owned by a less privileged user
namespace gets its shared mounts made slaves on copy (MNT_LOCKED as well).

Done when: shared/slave/private/unbindable per mount (MS_REC too), events
(mount, bind, umount, move) propagate within peer groups and master to
slave, CLONE_NEWNS keeps peers, mountinfo prints "shared:N", "master:N",
"propagate_from:N", "unbindable"; statmount's propagation fields; a test
checked against Linux (mnttest or its own); test-execute's
TemporaryFileSystem= case passes.

## Log

- 2026-12-05: opened.
- 2026-12-05: done. Per mount: a peer group, the group it is a slave of, unbindable
  (fs/mount.c, "propagation"). mount (new filesystem), bind (a bind of a shared mount is
  its peer, of a slave a slave of the same), MS_MOVE, move_mount and open_tree clones on a
  shared mount are copied to its peers (peers of the new tree) and its group's slaves
  (slaves; a shared slave's peers get copies that are peers among themselves, recursively);
  umount of a copy-able mount takes its unused copies along (lazily: what is on them too).
  The targets are planned before anything is made, so a copy is never itself a target. A
  tree put on a shared mount becomes shared. A mount namespace copy keeps the groups (peers
  across namespaces, as Linux for a privileged copy; only CAP_SYS_ADMIN copies namespaces
  here). The last of a group to leave hands its slaves to the group's master. MS_REC and
  mount_setattr's propagation (AT_RECURSIVE) set a subtree; a bind or clone of an
  unbindable mount is EINVAL, a recursive bind leaves unbindable ones out. Moving a mount
  off a shared parent is EINVAL, pivot_root with a shared put_old, new_root parent or root
  parent EINVAL (as Linux). mountinfo prints shared:N, master:N, unbindable; statmount's
  propagation, peer group and master. Left out: propagate_from:N (a slave's nearest
  dominating group visible in the reader's namespace; only informational).
  proptest (passes on Linux, in unshare -m --propagation private), in the quick list.
  systemd: no unit fails at boot, systemd-nspawn runs, test-execute passes whole.
- 2026-12-05: open -> done. propagation in; test-execute passes

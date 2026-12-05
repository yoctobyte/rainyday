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

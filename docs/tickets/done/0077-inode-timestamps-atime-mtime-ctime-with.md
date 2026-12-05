---
id: 0077
type: bug
area: fs
prio: 40
parent: 0070
blocked-by:
owner:
created: 2026-12-05
summary: Every inode keeps atime, mtime and ctime to the nanosecond (RAM, ext2/ext4, FUSE); stat and statx tell all three
---

# 0077 Inode timestamps: atime, mtime, ctime with nanoseconds (tmpfs had none, all read as mtime)

An inode had one time, mtime, in whole seconds, and stat gave it as atime
and ctime too. A RAM file (tmpfs, /tmp, /run) never set even that: every
one read as 1970. Found by systemd's test-copy (copy_times_full: atime's
nanoseconds), but anything comparing times (make, rsync, find -newer,
systemd's own checks) saw it.

Now: struct inode has atime, mtime, ctime and their nanoseconds.
fs_stamp() sets them; RAM inodes are stamped where inotify hears of the
change (fsn_inode MODIFY: mtime and ctime; ATTRIB: ctime; fsn_child: the
directory's mtime and ctime; a moved file's ctime), fs_changed stamps the
ctime for every filesystem, reads move the atime by relatime's rule. ext2
stamps its own (touch: contents; touch_c: a link, an unlink, a rename) and
keeps all three on the disk, with ext4's nanoseconds and epoch bits in a
large inode; its reads write the atime back when relatime moves it. FUSE
takes all three from the server and sends atime and mtime in setattr.
utimensat sets atime and mtime to the nanosecond (UTIME_NOW, UTIME_OMIT,
both omitted: nothing at all; a bad nanosecond count EINVAL before the
lookup, as Linux); utime sets both.

Done when: fstimetest passes on the RAM filesystem, ext2, ext4 and ext4
through fuse2fs, as on Linux; fsck clean.

## Log

- 2026-12-05: opened.
- 2026-12-05: Done: fstimetest (new, in the quick list and regress's disk runs) passes on RAM, ext2/1024, ext4/4096 and fuse2fs, and on Linux (tmpfs; ext4 noatime skips the read check); e2fsck clean. owned() writes a new inode back only when it changed it (a FUSE server's ctime moved by an extra setattr).
- 2026-12-05: open -> done.

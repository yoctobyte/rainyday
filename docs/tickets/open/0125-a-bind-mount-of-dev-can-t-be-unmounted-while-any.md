---
id: 0125
type: bug
area: fs
prio: 30
parent: 
blocked-by:
owner:
created: 2026-12-12
summary: umount of a bind of /dev is EBUSY while devices are open through the original; /proc/PID/fd names device files by the bind's path (NUC, PipeWire chroot)
---

# 0125 a bind mount of /dev can't be unmounted while any device is open (EBUSY), and /proc/PID/fd names every device file by the bind's path

Seen on the NUC (12-12, head feff288) while chrooting a PipeWire root from sda5: after `mount --bind /dev /mnt/rd/snd/dev`, `umount /mnt/rd/snd/dev` says EBUSY although nothing was opened through the bind (every process's open device files were opened through the original /dev), and `ls -l /proc/PID/fd` of every process (init, dropbear, acpid...) names its /dev files by the bind's path, /mnt/rd/snd/dev/... . `umount -l` works. Linux: a bind is busy only for files opened through it; a file's name is the mount it was opened through (f->mnt).

Likely: the busy check counts opens on the tree's inodes (shared by both mounts) instead of files whose f->mnt is the mount; fs_name picks a mount for the inode instead of the file's own.

Done when: a bind of /dev unmounts while devices are open through the original; /proc/PID/fd names files by the mount they were opened through; a unit test (mnttest) checks both.

## Log

- 2026-12-12: opened.

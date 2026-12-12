---
id: 0126
type: feature
area: fs
prio: 55
parent: 
blocked-by:
owner:
created: 2026-12-12
summary: a stranger's USB stick, SD card or CD image mounts: NetBSD's cd9660, msdosfs, udf in a confined rump process speaking FUSE; ntfs-3g and exFAT's FUSE driver unchanged; never parsed in the kernel
---

# 0126 Removable-media filesystems: ISO 9660, FAT, UDF through a rump filesystem server over FUSE; NTFS and exFAT through their FUSE programs

Rainyday mounts ext2/3/4 only. Most removable media are something else: USB sticks and SD cards FAT32 or exFAT, Windows disks NTFS, CD/DVD images and many installer sticks ISO 9660 or UDF. Found on the NUC 12-12: the owner's SanDisk stick's partition is ISO 9660 ("3.3.1-35-amd64") and does not mount (EINVAL).

Owner (12-12): this way, and these licences.

The plan:
1. **rumpfs-fuse**: one server, drivers/rumpfs: a rump kernel with NetBSD's filesystems (all in our tree, unpatched: sys/fs/cd9660, msdosfs, udf; later hfs, ext2fs as a comparison) mounted on the block device it is given, answering the kernel's FUSE requests (kernel/fs/fuse.c, ticket 0057: Linux's protocol) with rump_sys_* calls. Confined as rumpnic and rumpusb are: its own user, seccomp, no capabilities, only the device and /dev/fuse. Untrusted media are parsed there, never in the kernel (the isolation goal, 0016/0051).
   - cd9660 first (Rock Ridge, Joliet), then msdosfs (FAT12/16/32, read-write: long names, timestamps, fsync), then udf.
   - tools/rump-build.sh builds the libraries (librumpfs_cd9660, _msdos, _udf); glue only, no patches to NetBSD (the owner's rule).
2. **ntfs-3g** (read-write NTFS; GPLv2+, its library possibly LGPL: check before shipping) and **exFAT** (relan's fuse-exfat, GPLv2+; exfatprogs for mkfs/fsck) as Alpine builds them, unchanged: separate processes over FUSE, as on Linux (licences: separate programs; source and licence text shipped as Alpine does).
3. **mount -t TYPE and automount**: mount(8)'s fuse helpers (mount.vfat, mount.iso9660, mount.ntfs-3g, mount.exfat) so `mount /dev/sdb1 /mnt` works by the type blkid finds; udev/udisks can then mount sticks on a desktop.

Tests: images made on the host (genisoimage/xorriso with RR+Joliet, mkfs.vfat, mkudffs, mkntfs, mkexfatfs) mounted in QEMU: listing, long and Unicode names, sizes, timestamps, reading every file byte-exact; FAT, NTFS, exFAT also written and fsck'd on the host after. Then the NUC: the owner's stick (ISO 9660) and a FAT stick, read-only first.

Done when: on the NUC a FAT32, exFAT, NTFS stick and an ISO 9660 image mount by `mount DEV DIR` and read byte-exact; FAT, exFAT and NTFS written and fsck-clean on Linux after; all parsing in confined processes; QEMU tests for each type in the regression.

## Log

- 2026-12-12: opened.

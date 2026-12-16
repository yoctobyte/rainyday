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

## Log

- 2026-12-12: step 1, rumpfs (drivers/rumpfs/rumpfs.c, `make -C drivers RUMP=... rumpfs`): NetBSD's cd9660, msdosfs, udf (and libdisk, for getdisksize) linked unpatched into one static program; the device is the rump kernel's /dev/disk (etfs), FUSE requests become rump_sys_* calls; NetBSD's struct stat and mount arguments declared with their own member types (LP64 both: same layout; stat's size asserted), its errnos translated. Mounted on DIR as fuseblk.TYPE, then confined (65534, seccomp, empty root). tools/rumpfstest.sh (QEMU): ISO 9660 with Rock Ridge + Joliet and Joliet alone byte-exact (long, spaced, Unicode names; symlink; writes EROFS); FAT32 on a virtio disk byte-exact, written (file, dir, rename, delete, truncate, 2 MiB), read back after a remount, fsck.fat clean on the host and mtools reads the same bytes; the server exits on umount. PASS.
  - Found on the way: lib/confine's empty root kept the namespace's copies of every mount, so a FUSE server confined after mounting never saw its umount (and any confined driver pinned disks mounted before it started). Now every mount not on the way to the empty root is detached (lazily) in the driver's namespace. vfiotest, rumpusbtest, rumpnictest PASS.
  - Around NetBSD, not patches: (a) msdosfs keeps FSInfo's free count only with the fourth signature at byte 1020, which mkfs.fat does not write, so the count went stale after writes; rumpfs sets it to 0xFFFFFFFF ("unknown", Microsoft's spec) before the first change to such a disk; (b) msdosfs ignores the NT lower-case flags, so 8.3-only names are shown lower case (Linux's shortname=lower; -o shortname=upper to keep NetBSD's); (c) DESTROY unmounts in the rump kernel before answering, so umount returns with the disk whole.
  - Not yet: UDF untested (no mkudffs here), the NUC stick, mount helpers (step 3), exFAT (step 2; NTFS through ntfs-3g already runs, tools/fuse-alpine.sh from 0057).
- 2026-12-12, NUC (4ec1320, rumpusb + usbhid storage: the stick is /dev/nbd0): `mount -t iso9660 /dev/nbd0p1 /mnt/i` (busybox mount runs /sbin/mount.iso9660 -> rumpfs -d) mounts the owner's stick, a Clonezilla Live ISO; its 405 MB filesystem.squashfs read in 24 s (~17 MB/s; raw reads of the stick 21.5 MB/s), md5 the same as Linux's iso9660 driver gives in Alpine. The server uid 65534, seccomp 2; it exits on umount. `rumpfs -d auto /dev/nbd0` (the whole disk, a hybrid ISO) mounts too. A FAT32 made on plexus, put at the stick's 8 GiB offset (the 64 MiB there saved, restored after, md5 checked): through `losetup -o` (a loop over a block device: new, 4ec1320) and `mount -t vfat`, files byte-exact, 16 MiB written in 3 s, a directory, a rename, a delete; read back after a remount; in Alpine fsck.fat -n clean (rc 0) and mtools reads the same bytes.
  - Next: exFAT (Alpine's fuse-exfat), `mount DEV DIR` without -t (busybox tries only the kernel's types: a blkid step), UDF (no image maker here yet), FAT timestamps in local time (NetBSD writes UTC with gmtoff 0; FAT keeps local time by convention).
- 2026-12-12: step 2: exFAT through Alpine's fuse-exfat 1.4.0 (community; libfuse3), unchanged: tools/fuse-alpine.sh now also makes an exFAT image (mkfs.exfat), writes a long-named file, a directory and a 1 MB program into it in the guest, reads them back after a remount, and checks it here after (fsck.exfat -n clean). NTFS (ntfs-3g) and ext4 (fuse2fs) as before. PASS.
  - Plain `mount DEV DIR` (no -t): busybox mount tries only the kernel's own types then and never a helper, as on Alpine Linux for ntfs-3g. util-linux's mount (blkid's type, then /sbin/mount.TYPE) would make it work; that is the live userland's choice (rainyday-userspace's side). Automounters (udisks) pass the type and work as is.
  - Left: UDF test, the FAT local-time question, NTFS and exFAT sticks on the NUC (needs a stick formatted so: none here yet).
- 2026-12-13: step 3: UDF. rumpfs finds a UDF image's sector size by its anchor (tag 2, location 256, at sector 256 of 2048, 512 or 4096 bytes) and sets RUMP_BLKSECTSHIFT before rump_init: NetBSD's udf takes the disk's sector size, rump's block device said 512, so an optical image was 'no udf filesystem' (no NetBSD change). rumpfstest: the guest makes a UDF image of the Joliet tree with Alpine's genisoimage -udf (cdrkit; run only in the guest), rumpfs mounts it as udf, every file's md5 the host's. PASS on gcc and pxx. Left: the FAT local-time question, NTFS/exFAT sticks on the NUC (none formatted so here).
- 2026-12-13: FAT times in local time, as Linux's vfat (the system's zone): rumpfs passes msdosfs the local offset at mount (TZ or /etc/localtime, read before the confinement); -o tz=UTC and -o time_offset=MINUTES as Linux's. rumpfstest: written under TZ=CET-1, guest.txt's stored hour (mtools, on the host) is UTC's + 1. PASS on gcc and pxx. Left: NTFS/exFAT sticks on the NUC (none formatted so here).
- 2026-12-13: NTFS, exFAT and FAT32 on USB sticks in QEMU (poke: images, not real sticks, for now): tools/usbfstest.sh. Three images made here, each a usb-storage stick on qemu-xhci; rumpusb + usbhid -b make them /dev/nbdN; Alpine's ntfs-3g and fuse-exfat unchanged (run in the guest only) and rumpfs for FAT mount them; a long-named file, a directory, 2 MiB, a rename, a delete; unmounted, mounted again, read back. Here after: ntfsfix -n, fsck.exfat -n, fsck.fat -n clean; ntfscat and mtools give the same bytes. PASS on gcc and pxx. Left: a real stick on the NUC, later.
- 2026-12-16: NTFS and exFAT on the real stick, NUC (head 9fb0f1d, full mklive; the Cruzer as nbd0 through rumpusb + usbhid storage): images made on plexus put at the stick's 8 GiB offset (the 128 MiB there saved and put back after, md5 checked), each through `losetup -o`; Alpine 3.24's ntfs-3g and fuse-exfat unchanged (copied in for the run, not in the image): a long-named file, a directory, 3 MB of random bytes, a rename, a delete, 16 MiB written; unmounted, mounted again, all read back (md5 the same). Taken back to plexus: ntfsfix -n clean, fsck.exfat -n clean, ntfscat the same bytes. So every type of the 'done when' has now mounted on the NUC from the stick.
  - Found on the way (fixed in 9fb0f1d): every raw write to a block device walked the whole block cache (bcache_forget, ~0.7 ms on the NUC): a loop device took 5.5 MB/s in 4 KiB writes even over tmpfs (now 1.8 GB/s); NTFS's 16 MiB 6 s -> 3 s.
  - exFAT's 16 MiB still 25 s (0.65 MB/s; raw 4 KiB writes to the stick 3.8 MB/s): fuse-exfat writes a cluster at a time with its FAT and bitmap between, straight to the stick; Linux's page cache over the block device merges these, Rainyday has none for a raw device. Not fixed here: a write-back cache for raw block devices is its own piece of work.
  - Left: the live image with ntfs-3g and fuse-exfat as mount helpers, and `mount DEV DIR` by blkid's type (util-linux mount): the live userland's (rainyday-userspace).

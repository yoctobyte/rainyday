---
id: 0181
type: feature
area: fs
prio: 70
parent: 0171
blocked-by:
owner:
created: 2026-12-23
summary: FAT read and written by a small process of our own, in the core: the EFI partition an installer fills, USB sticks
---

# 0181 FAT in a process of our own

An installer that runs on Rainyday's core alone (Nodisx, 0171) must fill an
EFI partition, which is FAT32. The kernel has no FAT and parses no untrusted
media (0126); rumpfs has NetBSD's msdosfs, but is a rump build with its own
licence notices and not in the core. So the same way as ISO 9660 (0173): a
program of our own over FUSE, `drivers/fatfs`, MIT, built by pxx, confined.

Done when: a FAT32 partition is mounted, filled, unmounted and found whole by
fsck.fat; the same for FAT12 and FAT16; damaged volumes give errors, not
crashes; and Nodisx's installer makes a disk with it that starts.

## Log

- 2026-12-23: opened.
- 2026-12-23: drivers/fatfs written: FAT12/16/32, long names, read and write, FSInfo and the dirty marks kept. tools/fatfstest.py (no root, no VM: a script speaks the kernel's half of FUSE and keeps a model): 8 kinds of volume, 1500 random operations each with two seeds, checked by fsck.fat, mtools and fatfs -t, and 25 damaged copies of each, under ASan and UBSan: nothing found; six bugs put in on purpose are all caught. tools/fatfsvmtest.sh under Rainyday: PASS with gcc's and pxx's build. Left: Nodisx's installer with it; a real stick through usbhid.
- 2026-12-26: open -> done. the USB half, and a slow /dev/fuse. tools/fatfsvmtest.sh USB=1: the FAT32 disk on a USB stick (usbhid, nbd0), everything as on virtio; an fsync on it reaches the stick's own cache (QEMU counts the flush; 0217); a stick pulled out while mounted: a write says EIO, umount works, fatfs ends, what was fsynced is on it. PASS, and plain. The test had stopped finishing (more than 700 s) once dirpostest was in it: every read of /dev/fuse made and unmapped a kernel buffer of the size the server offered (136 KiB, with a TLB flush on every CPU) for a request of 100 bytes: 258 us a request under the big lock, now 3.8 (its next request's size, as /dev/usb-host). All of FUSE had it. The test takes 38 s now. Nodisx's installer fills its EFI partition with fatfs: its whole set passed on 1297a0c3 (its session's report). All of "done when" is met; a real stick is not tried.

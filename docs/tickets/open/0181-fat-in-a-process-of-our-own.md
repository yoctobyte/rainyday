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

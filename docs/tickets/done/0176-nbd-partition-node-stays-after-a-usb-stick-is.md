---
id: 0176
type: bug
area: dev
prio: 50
parent: 
blocked-by:
owner:
created: 2026-12-22
summary: usbstoragetest: after the stick is pulled out its partition's node /dev/nbd0p1 stays, though nbd0 empties
---

# 0176 nbd partition node stays after a USB stick is pulled


tools/usbstoragetest.sh (plain and CARD=1) fails at its last step: after
QMP device_del of the stick, usbhid says "storage nbd0 gone (unplugged)"
and nbd0 empties, but /dev/nbd0p1 is still there (the test expects
"ust: nbd0p1 gone, nbd0 is 0 bytes"; Rainyday drops a disk's partitions
when it empties, Linux at the next open).

Seen on seven 2026-12-22, kernel 42e1a70 (before 0172) and d220aeb alike,
busybox 1.36 static (Ubuntu's). Everything before it passes (the stick's
ext2 mounted, written, read back; the CD unit's disc in, md5, out).

Look at: nbdkeeper_detach / NBD_CLEAR_SOCK and NBD_DISCONNECT in
kernel/dev/nbd.c, and whether the disk's emptying calls blk_drop_parts
(and removes the nodes) when a partition is not open; whether a recent
change (0082's nbd requests up to 1 MiB, 5234c26; 0089) or the test's
busybox (it was the payload's before) changed the timing.

Done when: usbstoragetest passes (plain, CARD=1, BSIZE=4096) with nbd0p1 gone after the pull.

## Log

- 2026-12-22: opened.
- 2026-12-22: cause found. It was not nbd: since 5234c26 every write over 64 KiB to a stick failed (storage.c sent up to 120 KiB per bulk transfer; every host controller in drivers/lib takes at most 64 KiB). Data was lost, ext2's umount returned EIO and kept the mount, and the mount held nbd0p1. Fixed in c73f775 (64 KiB pieces; umount finishes after a writeback error; nbd says its failed requests). usbstoragetest now compares the stick's /big with the guest's md5 on the host and requires a successful umount. PASS plain, CARD=1, BSIZE=4096 and HC=ehci; FAIL with the old pieces. In the release (rainyday-2's checks). Close after the release.
- 2026-12-23: open -> done. c73f775 (in the release candidate b183a01): usbstoragetest passes plain, CARD=1, BSIZE=4096, HC=ehci

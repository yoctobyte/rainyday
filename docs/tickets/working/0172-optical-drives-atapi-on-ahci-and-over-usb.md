---
id: 0172
type: feature
area: dev
prio: 70
parent: 0171
blocked-by:
owner: rainyday (kernel)
created: 2026-12-22
summary: SATA optical drives (/dev/sr0) in the kernel, USB ones through usbhid: the installer reads its sources from the disc it booted from
---

# 0172 Optical drives: ATAPI on AHCI, and over USB

kernel/dev/ahci.c finds an ATAPI drive and leaves it alone. Wanted:

- `/dev/sr0`, major 11 as Linux's: 2048-byte sectors, read only, through
  the PACKET command (READ CAPACITY, READ(10), TEST UNIT READY, REQUEST
  SENSE).
- No disc, a disc changed, a drive that needs seconds to spin up: an
  error or a wait, never a hang.
- `/sys/block/sr0`, and the ioctls blkid and mount use on it.
- USB: drivers/usbhid/storage.c with a drive of 2048-byte sectors and of
  the CD/DVD type. The same ISO on a stick is an ordinary disk.

Written from the specifications (ATA/ATAPI, MMC, AHCI).

Done when: in QEMU, q35's ide-cd and a usb-storage CD both read a DVD-size
image back with the right checksum, with no disc and after an eject as
well, on the gcc and pxx kernels; then once on a real drive.

## Log

- 2026-12-22: opened.
- 2026-12-22: open -> working.
- 2026-12-22: ATAPI on AHCI done (kernel/dev/ahci.c). An ATAPI port gets a slot as a disk does; PACKET (0xA0) commands by DMA with the CDB in the table: TEST UNIT READY, READ CAPACITY (10), READ (10), REQUEST SENSE after a CHECK CONDITION (the key from the error register, ASC/ASCQ from the sense data), START STOP UNIT, PREVENT ALLOW MEDIUM REMOVAL. /dev/sr0 .. (major 11), read only, logical block size 2048 (BLKSSZGET, /sys/block/srN/queue), removable 1, no partition scan (a hybrid ISO's MBR is ignored, as Linux's sr). Each open looks at the disc (the blkdev's new open hook): a drive becoming ready is waited for up to 30 s; no disc is ENOMEDIUM, or a size-0 device with O_NONBLOCK, as Linux's; a changed disc (unit attention, another size) drops the cache's blocks of the old one, and reads fail (EIO) from the change until that open. Reads not on 2048-byte blocks read the blocks around them. ioctls (the blkdev's new ioctl hook): CDROM_GET_CAPABILITY, CDROM_DRIVE_STATUS (tray open, no disc, not ready, ok), CDROM_DISC_STATUS, CDROM_MEDIA_CHANGED, CDROMEJECT (EBUSY while mounted; the cache dropped), CDROMCLOSETRAY, CDROM_LOCKDOOR. A PACKET command's time limit is 20 s (spin-up); its failures are not logged as faults. user/srtest.c (in the quick list; skipped without a drive): q35's ide-cd with a sparse 4.7 GB disc (2,295,104 blocks, a stamp each 64 MiB), read whole and checked (143 MiB/s gcc, 104 pxx kernel), an unaligned read across a stamp, writes refused, eject (reads fail, open ENOMEDIUM, O_NONBLOCK size 0), the tray closed (the disc again, the same size), an empty second drive (ENOMEDIUM, CDS_NO_DISC). On seven: gcc and pxx kernels, the test built by gcc and by pxx. Left: the USB CD (drivers/usbhid/storage.c already takes type 5 read-only; the DVD-size check is being run), and a real drive.
- 2026-12-22: USB: nothing to change in drivers/usbhid/storage.c (a type-5 unit read only in 2048-byte blocks, its medium polled). tools/usbstoragetest.sh's DISC_MB=4482: CARD=1's disc 4.7 GB (sparse, a stamp each 64 MiB). On seven both sizes come as a read-only nbd1 of 2048-byte blocks, read whole with the host image's md5 (4 MiB f8efad5f, 4482 MiB 2c73f86b), and go on the eject. The test as a whole says FAIL, on the stick's part: after the pull, /dev/nbd0p1 is still there. The same on 42e1a70 (before 0172): not this ticket's; to look at separately. Left for 0172: a real drive (SATA, USB).
- 2026-12-24: 12-24: usbstoragetest's FAIL at the pull (nbd0p1 still there) no longer happens on head (be2e9d06): plain, CARD=1 and CARD=1 DISC_MB=4482 all PASS on seven, nbd0p1 gone at the pull, the disc's md5 2c73f86b again. blk_rescan at nbd's end returned 0 each time (a debug print, not kept). Probably c73f7754 (bulk transfers of at most 64 KiB: writes over 64 KiB had failed), which came after. Left for 0172: a real drive (SATA, USB).

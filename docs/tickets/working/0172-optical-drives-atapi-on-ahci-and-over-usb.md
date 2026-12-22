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

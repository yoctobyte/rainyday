---
id: 0063
type: feature
area: acpi
prio: 80
parent: 
blocked-by:
owner:
created: 2026-11-21
summary: Write caches flushed, the other CPUs stopped, devices quiet and the IOMMU off before the machine goes off or restarts; the ACPI sleep sequence as the specification gives it; more ways to restart; panic=N; the power button turns it off
---

# 0063 Shutdown and reboot as a real PC needs them

The owner (2026-11-21): on real hardware we want proper shutdown and
reboot. What the kernel did, read 2026-11-21:

- Disks' write caches were never flushed: no FLUSH CACHE (AHCI), no
  Flush or shutdown notification (NVMe), no VIRTIO_BLK_T_FLUSH. A real
  disk can lose what it said it wrote, if the power goes then.
- The other CPUs ran on through power off, restart and panic (VEC_STOP
  had a handler, nobody sent it; a CPU spinning for the big lock has
  interrupts off, so it needs an NMI).
- Devices kept their bus mastering, and VT-d its translation, into the
  firmware's restart (Linux turns VT-d off at shutdown: some firmware
  hangs on a machine left so). A driver's device with DMA on and the
  IOMMU off can write anywhere: bus mastering goes off first.
- PM1 control was written as SLP_TYP|SLP_EN in one write, clearing
  SCI_EN and the rest; the specification (7.4.2.1) has SLP_TYP first,
  then SLP_EN, the other bits kept, WAK_STS cleared and the GPEs off.
- Restart: the FADT's reset register (I/O or memory, not PCI
  configuration space), the keyboard controller, port CF9, with no wait
  between them and nothing after.
- The QEMU exit port (0xF4) was written on any machine.
- No panic=N (restart N seconds after a panic): an unattended box stays
  down.
- KEY_POWER reached user space, and nothing there listened.

Done when: each of these is done and checked in QEMU (the flushes and
the shutdown notification seen in QEMU's trace; restart by each way;
power off through the power button in the live image); gcc and pxx.

## Log

- 2026-11-21: opened.
- 2026-11-21: Done (2026-11-21): all of the above. tools/downtest.sh (in regress's ACPI section), gcc and pxx: q35 with 4 CPUs (3 busy) and a SATA, an NVMe and a virtio disk, each written: QEMU's trace shows FLUSH CACHE EXT and the NVMe Flush and shutdown notification, the kernel names each disk flushed, the machine goes off through \\_S5; every reboot= way restarts pc and q35 (pc's FADT has no reset register: reboot=acpi goes on to the keyboard controller there); panic=1 restarts after a double fault; busybox acpid with the live image's handler turns the machine off on QMP system_powerdown. A planted bug (no NMI sent) is caught: 'other CPUs did not stop'. The live ISO (mklive over the Alpine minirootfs) went off through acpid, poweroff and init on QEMU's power button. Not checked: a real PC.
- 2026-11-21: Left: USB disks (usbhid serves them as nbd devices) get no flush: nbd's NBD_CMD_FLUSH (when the server sets NBD_FLAG_SEND_FLUSH) and usbhid's SCSI SYNCHRONIZE CACHE. busybox init's ::shutdown umount -a -r runs before it kills usbhid, so what was written reaches the stick; its own cache is not flushed.
- 2026-11-21: open -> done. precommit green both kernels; downtest PASS gcc and pxx
- 2026-11-21: First real PC, 2026-11-21: fordprefect (HP Pavilion 500-301nd, AMD A10-7800, UEFI, no IOMMU), the live image by GRUB's grub-reboot from its Ubuntu disk with rainyday.run/report/reboot=1: the job ran and reported, then the restart (FADT reset register, CF9 value 6) brought it back to Ubuntu 9 s later. Power off there: not checked yet (needs someone at the box to press the button).

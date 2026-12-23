---
id: 0180
type: feature
area: build
prio: 60
parent: 0171
blocked-by:
owner:
created: 2026-12-23
summary: rainyday-install onto a USB stick: said done, but the kernel found no root (its USB driver is a program on that stick); now a small initramfs starts usbhid first
---

# 0180 An installed system that starts from a USB disk

rainyday-install onto a USB stick (nbdN, served by usbhid) said "done", but
the installed system panicked at start: `root=UUID=...: no such disk`. The
stick's driver is a program, and it lay on the stick.

Now such an install gets `/boot/initrd-usb` (2.5 MB: busybox, musl's loader,
usbhid): it starts usbhid on every controller, waits for the root by its UUID
(60 s, then a shell), mounts it and hands over with switch_root. usbhid keeps
serving the disk from there; init's own instances wait for controllers nobody
holds. The boot line has no `root=`, which the kernel would look for itself.

Left: an image with USBDRIVER=rumpusb (refused with a message); a real
machine; what a stick pulled out while running does to the system.

Done when: installed onto a stick from the live image and started by BIOS and
by UEFI, a write before power-off is on the stick; the same on a real machine.

## Log

- 2026-12-23: opened.
- 2026-12-23: done in QEMU: live stick (BIOS) to a second stick, started by BIOS (7 s) and UEFI (10 s); 60 MB written just before poweroff, without sync, right on the host, e2fsck clean. The disk list leaves out nbd nodes nothing is on (with them there was never only one disk).
- 2026-12-23: tools/installtest.py: live image to installed disk to both firmwares, each disk read on the host after power-off: usb-bios-usb and cd-uefi-nvme ok.

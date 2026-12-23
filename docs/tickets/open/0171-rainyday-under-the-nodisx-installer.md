---
id: 0171
type: umbrella
area: build
prio: 75
parent: 
blocked-by:
owner:
created: 2026-12-22
summary: what the Nodisx installer needs from Rainyday: a core that ships as a binary (kernel and usbhid, no GPL), and the rest built on the user's machine
---

# 0171 Rainyday under the Nodisx installer

Nodisx (a project of its own) installs a system by building it on the
user's machine. Its disc carries three projects as binaries: pxx, Rainyday
and busybox, each with its source. The owner's decisions, 2026-12-22:

1. usbhid ships as part of Rainyday's core. It is our own MIT code and pxx
   builds it. Without it the bare kernel has no USB: often no keyboard.
2. The disc is an ISO, read from the optical drive, with a USB stick as
   the fallback. Sizes are planned for optical discs (CD, DVD).
3. Graphics drivers are built on site only (PROVENANCE.md).

Measured on 2026-12-22 (39a6599, the pxx-built kernel with only busybox,
QEMU q35): virtio-net, e1000 and e1000e get a DHCP lease and a ping
through; rtl8139 and vmxnet3 have no driver. Realtek and Intel's igc need
rumpnic, built on site from source on the disc.

Children: 0172 (the drive), 0173 (its filesystem), 0174 (graphics). Also of
use: 0065 (gpud), 0082 and 0089 (USB).

Done when: Nodisx's ISO, booted from an optical drive and from a USB
stick, installs a system with only Rainyday's kernel and usbhid as
Rainyday's binaries.

## Log

- 2026-12-22: opened.
- 2026-12-23: Nodisx's full disc (its session, BIOS, CD, c8659f3): installs unattended and the disk starts by itself to a login; Rainyday's binaries: the kernel, usbhid, isofs, fatfs. The same disc written to a USB stick starts by BIOS and by UEFI and isofs reads it from there (afe935e). UEFI from a CD is slow in QEMU, 13 to 60 s and more: the loader reads the kernel and initramfs 2 KiB at a time (18244 reads); not Rainyday's, which has not started then. Still: the install from a stick, by UEFI, and onto a USB disk.
- 2026-12-23: the same disc (c8659f3): the full unattended install from a USB stick (BIOS) and from CD by UEFI both end with 0, and each installed disk starts alone to a login (QEMU q35, seven, 14 minutes each). So its 'done when' is met in QEMU, with two more binaries of ours on the disc than it names: isofs (to read the disc) and fatfs (the EFI partition), both our own MIT code built by pxx. Left: a published commit for Nodisx to pin (the owner's go), an install onto a USB disk (0180's initramfs, Nodisx's to add), a real machine.
- 2026-12-23: Nodisx, in QEMU: the full install from a USB stick by UEFI passes too (so CD and stick, BIOS and UEFI: all four), and onto a USB disk, by BIOS and by UEFI: the installer gets a step that writes the disk's initramfs (usbhid, busybox, the root found by its UUID), given to its session as a patch. Each installed disk starts alone to a login. Left: a published commit to pin (the owner's go) and real machines.

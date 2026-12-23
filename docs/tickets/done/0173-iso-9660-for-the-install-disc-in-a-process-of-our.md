---
id: 0173
type: feature
area: fs
prio: 70
parent: 0171
blocked-by:
owner: rainyday-2
created: 2026-12-22
summary: a disc's ISO 9660 read by a process, not the kernel, without a rump build: part of the core the installer ships
---

# 0173 ISO 9660 for the install disc, in a process of our own

The kernel does not parse untrusted media (the owner, 0126), and the
install disc is one like any other. rumpfs reads ISO 9660, but is a rump
build: large, and not in the core Nodisx ships. Two ways:

- a small read-only ISO 9660 server of our own over FUSE (MIT, built by
  pxx, confined as rumpfs is): Rock Ridge names, files over 4 GB in
  several extents;
- or rumpfs shipped as a binary with NetBSD's notices, if its pxx build
  turns out small and simple enough.

The first looks better: one more small program in the core. It must find
the disc by its label, on sr0 or on a stick.

Done when: the program, built by pxx, mounts a DVD-size ISO from
/dev/sr0 and from a stick, every file's checksum right, and damaged
images give errors, not crashes.

## Log

- 2026-12-22: opened.
- 2026-12-22: open -> working. claimed by rainyday-2
- 2026-12-22: drivers/isofs: our own FUSE program (MIT, 0.5 MB built by pxx): Rock Ridge, Joliet, plain names; files over 4 GB; found by LABEL=NAME, sr* first, -w SECONDS to wait; confined; -t reads a whole disc and prints CRC-32s. tools/isofstest.sh (host and QEMU; gcc and pxx, program and kernel; a 4.5 GB file) PASS on seven; tools/isofsfuzz.py under ASan and UBSan: 5487 damaged images, nothing found. Found on the way: drivers/lib/confine.c detached the other mounts after covering its root's directory, so a FUSE server mounted beneath /tmp or /var/empty never ended after umount; now before. confine_test ok with and without IOMMU. Left: from /dev/sr0 (0172) and from a USB stick through usbhid.
- 2026-12-23: working -> done. from a SATA CD drive (/dev/sr0) and from a USB stick (usbhid's /dev/nbd0) too: isofstest MEDIA=sr0 and MEDIA=usb PASS on seven, a 4.5 GB file included (isofs by gcc there; by pxx from a virtio disk, before). The live image mounts iso9660 with it (mount.iso9660).

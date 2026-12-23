---
id: 0179
type: feature
area: boot
prio: 40
parent: 0171
blocked-by:
owner: rainyday (kernel)
created: 2026-12-23
summary: the Nodisx licence-failsafe boot's kernel side: the pc kernel on shipped binaries alone, tested
---

# 0177 licence-failsafe boot: the kernel on shipped binaries alone


Nodisx's licence-failsafe boot entry (nodisx docs/DESIGN.md, owner
decision 2026-12-22, 140c832) runs on the shipped binaries alone:
Rainyday, usbhid, BusyBox, Limine. No firmware, no drmhost, nothing
fetched or built: the firmware's framebuffer, USB, and the built-in
network drivers (virtio, e1000/e1000e). pixx-cc owns the menu entry.

Kernel side (default taken overnight, easy to undo; for the owner in the
morning): no profile of its own. The pc kernel already needs nothing
else: the boot framebuffer (CONFIG_FB, the screen console), virtio and
e1000 in the kernel, USB through usbhid (in the core). A second kernel
would be one more binary to ship and test. What is left:

- A test (tools/failsafetest.sh): the pc kernel with an initramfs of
  only the core, usbhid and busybox, in QEMU with UEFI's (or Limine's)
  framebuffer and no GPU driver: the console on the framebuffer, a USB
  keyboard's keys, a USB stick read, DHCP on virtio-net and on e1000e.
- If something in the kernel waits for a driver process that is not
  there (gpud, drmhost), it must go on without it.
- The line with 0174 (rainyday-2: images without drmhost binaries):
  0174 builds the drivers on site, this entry never starts them.

Done when: that test passes on the pc kernel, gcc- and pxx-built.

## Log

- 2026-12-23: opened.

---
id: 0065
type: feature
area: dev
prio: 40
parent: 
blocked-by:
owner:
created: 2026-11-22
summary: (with 0064) The ISO boots "auto" by default: a userland gpud (started by the reference /init) matches each display controller to a driver process (drmhost-radeon, -i915, -amdgpu), gates it and starts it; on failure the boot framebuffer (or a serial/network console) stays. "safe graphics" is framebuffer only. Policy in userland, mechanism in the kernel.
---

# 0065 Auto graphics: gpud picks a driver process per card, the boot framebuffer as the fallback

The owner's direction (2026-11-22): universal drivers, best effort on the
drivers we carry (high odds they just work), falling back to the
framebuffer; the ISO offers "safe graphics" beside it. A kernel with a
reference /init is fair: the policy lives there, as Linux keeps udev and
modprobe out of its kernel. Licences are no question: the distro compiles
everything on install, so licences mix freely (with thanks).

**The kernel: mechanism.**
- The gate, /dev/dri-host, the screen handed to the gate with its card
  (done: screen_gated, fb_gated).
- The way back: a gated card released before its driver touched it gives
  the boot framebuffer back (screen and /dev/fb0). After a driver
  reprogrammed the card the firmware's mode is gone: no way back then
  (the console stays on serial or the network).
- A console on the driver's screen: drmhost names the driver's console
  buffer (radeon's fbdev buffer in VRAM: "fb mappable at ...") through a
  new dri-host ioctl; the kernel's text console draws there.
- `rainyday.graphics=safe|auto` on the command line, passed to userland
  (Linux's nomodeset is the model).

**Userland: gpud, the reference policy (in the live image's rc).**
1. The display controllers (PCI class 03xx) from /sys.
2. Each matched against a vendor:device table made at build time from the
   drivers' own MODULE_DEVICE_TABLEs (pci_device_id), per binary.
3. Gated (driver_override, drivers_probe), its drmhost started.
4. Given up when it does not attach in time, crashes, or lights no
   connector: before it touched the card, the card is released and the
   framebuffer comes back; after, the console stays where it is and the
   next boot says so (and may choose safe graphics itself).
- One binary per driver family: drmhost-radeon, drmhost-i915,
  drmhost-amdgpu (radeon alone is 31 MB; each fails and is debugged on
  its own).

**The drivers, in this order** (0064): radeon (done, ford's R7 360);
i915 next (drm-kmod; most laptops); amdgpu (drm-kmod; every AMD card
after ford's); nouveau last if ever (not in drm-kmod: Linux's own, as
bochs; weak on newer NVIDIA anyway, the framebuffer is an honest answer).
Hardware: the owner has plenty to toss at it over Ethernet (network boot,
as ford: docs/netboot.md).

Done when: the ISO boots auto by default on ford (radeon) and on an Intel
machine (i915), each falling back to the framebuffer when its driver is
withheld or made to fail, and "safe graphics" boots framebuffer only.

## Log

- 2026-11-22: opened.

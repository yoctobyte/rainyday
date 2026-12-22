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
after ford's); nouveau after those, a real target (not in drm-kmod:
Linux's own, as bochs is; open, and mode setting with some acceleration
on every NVIDIA generation, which is the aim: any acceleration and mode
setting, not speed). NVIDIA's own open kernel modules: experimental, if
ever.
Hardware: the owner has plenty to toss at it over Ethernet (network boot,
as ford: docs/netboot.md).

Done when: the ISO boots auto by default on ford (radeon) and on an Intel
machine (i915), each falling back to the framebuffer when its driver is
withheld or made to fail, and "safe graphics" boots framebuffer only.

## Log

- 2026-11-22: opened.
- 2026-11-24: The owner: the MVP is one ISO that boots in graphics mode
  anywhere; hardware comes at the owner's pace, so be ready for any card.
  The work, in order:
  1. The kernel's way back: vfio-pci's unbind (Linux's sysfs file) for a
     gated device nobody holds: its command register as before the gate,
     the console and /dev/fb0 back on the boot framebuffer.
  2. `drmhost --ids`: the driver's own PCI table (pci_device_id, from its
     registration), printed; mklive runs it at build time for the table
     gpud matches against.
  3. rainyday-gpud (tools/live): rainyday.graphics=safe|auto (auto the
     default); each display controller matched, gated, its drmhost
     started as drv-gpu; given up (killed, unbound) when no card is
     served in time.
  4. mklive: the drmhost binaries, their firmware (linux-firmware's
     radeon, amdgpu, i915, nouveau), gpud in inittab, a "safe graphics"
     GRUB entry. Checked in QEMU: bochs auto, safe, and a driver made to
     fail (the framebuffer back).
  5. amdgpu (drm-kmod), then nouveau (Linux's tree, as bochs).
- 2026-11-24: Steps 1 to 4 done. The kernel's way back:
  - /sys/bus/pci/drivers/vfio-pci/unbind gives back a gated device that
    nobody holds (vfio_unbind).
  - If no driver ever opened it, the device is as it was: its command
    register, its DMA untranslated again (iommu_pass).
  - If a driver had it, it is reset, with its DMA kept off.
  - In both cases the console and /dev/fb0 go back to the loader's screen
    (screen_ungated, fb_ungated).
  - A device bound again reuses its gate slot and node.
  `drmhost --ids` prints the PCI tables the binary's drivers register
  (wrapped at link time: drm/ids.c). There are 704 entries for bochs plus
  radeon, and 365 for i915.

  drmhost now runs as DRM_UID/DRM_GID once it serves the card.

  The console also works on a driver whose fbdev is in memory (Linux's
  shmem fbdev: bochs, ast, mgag200 and the like):
  - It was a stub in gem_memfd.c and is now ours: a client framebuffer on
    a memfd.
  - The kernel maps the memfd's pages (kpages_map) and draws on them
    (DRIHOST_CONSOLE with a memfd).
  - drmhost asks DRIHOST_DRAWN 25 times a second and flushes via the
    damage handler.

  tools/live/rainyday-gpud implements the policy (safe/auto, match, gate,
  start as drv-gpu, give back on timeout or exit).

  mklive:
  - installs drivers/gpu/build/drmhost* (drmhost as drmhost-radeon), the
    table, and the families' firmware (from /lib/firmware, unpacked);
  - adds the drv-gpu user and starts gpud from inittab.
  mkiso has a "safe graphics" entry.

  Checked: tools/gpudtest.sh (in precommit), three boots through GRUB
  with QEMU's VGA:
  - auto: bochs served, the console live on its buffer, drmhost as uid
    152;
  - safe: nothing gated;
  - fail: a driver that exits; the card is given back untouched and the
    console returns to the firmware's screen.
  The full live ISO (172 MB) does the same with -vga std. With -vga
  virtio (no driver here) it keeps the firmware's screen.

  The VBIOS through the gate: VFIO's ROM region (read only). The kernel
  takes it from ACPI's VFCT, else the ROM BAR (when the firmware gave it
  an address), else the legacy shadow at 0xC0000 for the boot display.
  Each image is checked (0x55AA, PCIR with the device's vendor).
  drmhost reads the region when GPU_ROM is not set. In gpudtest, QEMU's
  VGA BIOS comes through the ROM BAR. Not yet checked on ford, where
  radeon needs it.

  Still to do:
  - i915's OpRegion and stolen memory;
  - amdgpu and nouveau;
  - the initramfs uncompressed in memory (firmware alone is ~100 MB).

- 2026-11-25: /dev/fb0 on the display driver's console buffer (asked by pixx: fbdev programs, Xfbdev, LVGL): kernel/dev/fb.c follows DRIHOST_CONSOLE's buffer, 32 bits x8r8g8b8, in VRAM (mapped WC) or a memfd's pages (DRIHOST_DRAWN also true while it is mapped or written, so drmhost shows it); /dev/fb0 made then if the loader gave none. drmtest: fbtest on it, painted through a mapping, QEMU's screen shows it. Not yet: the VRAM case on ford (radeon); /sys/class/graphics/fb0 still the loader's or absent.
- 2026-11-26: rainyday-gpud: a driver's end now waits for the card to be free before saying it is given back. Since 4c543b2 (0053), a process still mapping the card's memory keeps it its driver's; the unbind is EBUSY then. gpud says once 'card held by pid N (comm)' (from /proc/*/maps, where a gated device's region now shows as anon_inode:[vfio-device], as on Linux) and tries again each second. gpudtest has a fourth boot, held: a stand-in driver that exits leaving a child mapping BAR 0. Asked for by pixx (a drmhost crash while Xorg maps VRAM).
- 2026-11-29: The initramfs's memory: page-aligned file data is kept where the loader put it (fs_adopt_pages, pmm's frame_adopt: the module's pages become the file's, one user each, freed with it; the last partial page copied so nothing past the end shows; pmm_release passes adopted pages), not copied: a 100 MB firmware set is no longer in memory twice at the peak. mkcpio.py --page-align-big aligns files of 64 KiB or more (small ones are copied anyway); mklive.sh uses it. tools/initrdadopttest.sh: 64 MiB and a 17-page file with a partial tail in a second-archive image, contents by sum, zeros past the end through mmap, a write read back, the replaced file the later archive's, 64 MiB back on rm; in 150 MiB the aligned image boots and the copied one runs out (error 12); gcc and pxx; in regress. ESP32-S3 (the archive in flash) unchanged. Not: a compressed initramfs (no decompressor in the kernel).
- 2026-11-29: Decision (2026-11-29, written down as asked while the owner is away): the remaining items wait for hardware, with a plan for each. i915's OpRegion and stolen memory: QEMU emulates no Intel GPU, and i915 is not in drmhost yet, so kernel support now would be untested and unused. The plan when an Intel box is netbooted: expose the OpRegion as Linux's vfio-pci does (a device-specific region, VFIO_REGION_TYPE_PCI_VENDOR_TYPE|0x8086, subtype IGD_OPREGION 1, read-only, found from config 0xFC ASLS and checked by its 'IntelGraphicsMem' signature, the RVDA extended VBT included), and stolen memory from BDSM (config 0x5C) with GMCH 0x50 giving its size, reserved at boot. amdgpu: poke's under 0064 (left open there), and the GPU is on dubaai's lease. nouveau: needs an NVIDIA card in a netbooted box. Open question for the owner: which Intel and NVIDIA machines can be netbooted for this.
- 2026-11-29: i915 OpRegion in the gate (not yet tried on Intel hardware): dev/vfio.c gives an Intel display device a device-specific region 9 with Linux's VFIO_REGION_INFO_CAP_TYPE (VENDOR_TYPE|0x8086, IGD_OPREGION), read-only, a copy of the 8 KiB at ASLS (config 0xFC as firmware left it, read at gate setup) taken only from a firmware-reserved range touching no RAM and saying IntelGraphicsMem; the extended VBT (RVDA/RVDS) put after it as version 2.1 like Linux. uapi vfio.h now has FLAG_CAPS and the cap structs. vfiotest: a non-Intel device keeps 9 regions, region 9 EINVAL. gatepm said 'no gated device' in units (not looked into: may need its own setup). Next: stolen memory (BDSM 0x5C / 0xC0 on gen11+, GMCH 0x50 GMS) as a Rainyday region; drmhost's i915 reading the region.
- 2026-12-01: Intel stolen memory, done the way a gated device needs it: the DMAR's RMRRs (reserved memory a device goes on reaching by DMA: the IGD's stolen memory and GTT, a USB controller's legacy buffers) are parsed (endpoint scopes, bridges followed for multi-hop paths) and mapped identity into a gated device's domain before it is attached, as Linux does for graphics; the driver itself reads BDSM and GMCH from its config space as on bare metal. Only firmware's memory (a reserved or ACPI entry of the boot memory map, touching no RAM): an RMRR over RAM would hand the device kernel pages and is refused, logged. The owner can't map over one (MAP_DMA EINVAL) nor unmap it (UNMAP_DMA leaves it, size 0); they're taken out before the domain is freed (not pinned pages: the leaf would unpin them) and the invariants audit skips them. intel_iommu=rmrr:BB:DD.F@BASE+SIZE adds one (firmware that leaves one out; QEMU's DMAR has none). vfiotest.sh gives the NVMe one at 0xfeffc000 (QEMU's reserved page range) with IOMMU=1/ir; vfiotest checks the refusals; PASS both modes. Not tried on Intel hardware.
- 2026-12-01: The legacy VGA ports through the gate (kernel/dev/vfio.c): region 8 (VFIO_PCI_VGA_REGION_INDEX) as Linux's vfio-pci gives it, the I/O ports 0x3B0-0x3BB and 0x3C0-0x3DF at their own offsets, bytes and words, for the device that decodes legacy VGA only (a display device on bus 0 when no bridge forwards VGA, else one below the bridge whose VGA Enable is set); the 0xA0000 window and every other port refused. i915 needs it: intel_vga_disable blanks the plane through the sequencer (SR01) and intel_vga_reset_io_mem touches the misc register. user/vgagatetest + tools/vgagatetest.sh (QEMU's std VGA and an NVMe gated; pc and q35+VT-d; precommit). Driver side: drivers/gpu/fbsd/machine/cpufunc.h routes inb/outb/... to host/pci.c's hc_ioport (the VGA region, or an I/O BAR of the device; else all ones, said once). Before it, i915's intel_vga.c had raw in/out instructions inlined, which fault in a process.
- 2026-12-13: NUC (Intel HD 6000, i915), head c4d381c (full mklive): auto took the card (drmhost-i915, card0). Made to fail (drmhost-i915 killed, 137): gpud said 'ended', 'the card given back'; the kernel reset it (DMA kept off) and put the console back on the firmware's screen (800x600, /dev/fb0 the firmware's). Found: /dev/dri/card0 and renderD128 stayed (open: ENXIO), so pixx's desktop would pick modesetting on a dead card, not fbdev. Now a DRM server's nodes go with it (as Linux's drm_dev_unregister); dritest: open with no server ENOENT. Also seen: the reset i915 kept reading 0xa41c9000 (its old scanout) every ~200 ms, blocked by the IOMMU: the display engine still running after the reset; whether the screen shows the console is not seen from here. Left: that, ford (radeon), safe graphics on real hardware.
- 2026-12-13: owner: the NUC's HDMI is broken and there is no mini-DisplayPort cable yet, so its screen cannot be checked for now. Left on the NUC (when a cable comes): whether the console shows after the i915 fallback.
- 2026-12-22: The owner: images handed out carry the graphics drivers as source, built on site (ticket 0174).

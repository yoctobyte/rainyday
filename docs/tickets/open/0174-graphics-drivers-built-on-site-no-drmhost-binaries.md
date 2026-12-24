---
id: 0174
type: feature
area: build
prio: 65
parent: 0171
blocked-by:
owner:
created: 2026-12-22
summary: an image without drmhost binaries; the drivers are built on the machine with pxx and gpud takes the card then
---

# 0174 Graphics drivers built on site, no drmhost binaries on images handed out

The owner, 2026-12-22: images handed to others carry the drmhost drivers
as source only (PROVENANCE.md). pxx builds all of them (docs/gpu.md), and
pxx's tools/nodisx/gpu has a recipe that needs only pxx, a shell and
simple tools; it passed with virtio on 2026-12-04.

- tools/mklive.sh: without drmhost binaries by default; an option keeps
  them for our own test machines, with their source as now (0088).
- gpud (0065): a driver that arrives after boot is noticed and its card
  taken, without a restart. Until then the firmware's framebuffer.
- Which drivers to build comes from the machine: the ids tables
  (`drmhost-X --ids`) have to be there without the binaries.
- Firmware files: which ones a card needs, their licences, and how they
  get there. They are binaries that nobody can build.
- The recipe kept in step with drivers/gpu: who runs record.sh, when.

Left in 0064 and 0065: real cards. amdgpu and nouveau have never driven
one, and no pxx-built driver has.

Done when: an image without drmhost binaries boots in QEMU to the
framebuffer, builds drmhost-virtio on the machine, and gpud serves
/dev/dri/card0 from it; then the same with radeon on ford.

## Log

- 2026-12-22: opened.
- 2026-12-23: mklive without drmhost binaries by default (GPU_BINARIES=1 keeps them, with firmware and source); drivers/gpu/pci-ids.txt, the cards' table, in the repository (drivers/gpu/mkids.sh; the built drivers' tables the same); gpud: a card whose driver is missing keeps the firmware's screen, /run/gpu/wanted names the driver, taken within seconds of its coming. gpudtest (five boots) PASS on seven. The installed system never started gpud: it does now, with a safe graphics entry; it also keeps rumpusb's lines. Image, NVMe install, BIOS and UEFI starts checked in VMs.
- 2026-12-23: drivers/gpu/fetch.sh fetches the three source trees; radeon, i915 and virtio built from nothing on seven, their table as pci-ids.txt, drmtest (virtio) PASS.
- 2026-12-23: tools/gpuonsitetest.sh PASS on seven: in a Rainyday VM pxx alone built the virtio driver from the recorded recipe (208 files, 259 s, 8 cores), gpud took the card when the program appeared, kmstest drew on it. The recipe leaned on the build host's headers: linux/futex.h and linux/sync_file.h are ours now, drm/drm.h comes from the driver's tree (the recipe must be recorded again, with PXX_NO_HOST_INCLUDE=1).
- 2026-12-23: firmware: a driver names the file it lacks, gpud keeps the card waiting and starts the driver again once /lib/firmware has it; tools/live/rainyday-gpu-firmware lists the files (radeon, amdgpu: the chip's whole set), shows the licence, asks, fetches from linux-firmware 20261124 and checks each against drivers/gpu/firmware.txt (1500 names, git's checksums, licences: mkfirmware.py). Tried for real on the host: the 12 files of ford's Bonaire. gpudtest's sixth boot (fw: a no, a wrong file, two rounds) PASS on seven; it found gpud not taking a card a second time without an IOMMU: fixed. Default chosen, the owner may differ: asked for each licence, never fetched silently. Left: a real card (radeon on ford); the recipe recorded again by the pxx session.
- 2026-12-23: the owner: ask the user, and say why (GPL code, built here). tools/live/rainyday-gpu-driver does it for the card gpud leaves waiting: why, a yes, the build with pxx, the binary put in place; rainyday-gpu-firmware says why it asks too. mklive: GPU_RECIPES and GPU_PXX put the source and pxx on the image. Recorded again from this branch with PXX_NO_HOST_INCLUDE=1 (pxx 0ac8f7f876): virtio 208 files, radeon 302. On seven: gpuonsitetest PASS through the new command, a no first (335 s, 8 processors); drmhost-radeon built from its recipe with pxx alone, gpudtest's six boots PASS with it (on bochs: no Radeon there). A recipe recorded from a tree without this branch's uapi headers does not build (linux/futex.h, linux/sync_file.h). ford (netboot, no disk) was started twice for the real card and never asked for a network boot: waits for someone at its screen. Its image was tried in a VM: the card listed, the question asked.
- 2026-12-24: two cards, one recipe (found by a Nodisx test: VGA and virtio-gpu): rainyday-gpu-driver, run as soon as /run/gpu/wanted had something, saw the first card only (gpud looks each up in its table, a while a card) and built nothing. gpud now says when each card has been looked at (/run/gpu/looked), the tool waits for that; exit 0 when a driver was built though another card's source is not here. tools/gputwocardstest.sh
- 2026-12-24: rainyday-gpu-driver started at boot before rainyday-gpud ran said "no card here waits" and built nothing (found by the Nodisx image's session). It gives gpud up to 10 s to start now (not with safe graphics, nor where gpud is not installed), then waits for its list as before.

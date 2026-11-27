---
id: 0064
type: feature
area: dev
prio: 40
parent: 
blocked-by:
owner:
created: 2026-11-21
summary: GPU support as the owner ordered it (display control first, then /dev/dri for X/Wayland/Mesa, then 3D), with Linux's DRM drivers unmodified on a LinuxKPI-style layer, in user space first (a kernel backend kept possible). The inventory is docs/gpu.md; first proof: bochs in QEMU.
---

# 0064 Linux's DRM drivers (bochs, then amdgpu, i915, nouveau) through a LinuxKPI-style layer: display control, /dev/dri, Mesa

The owner's direction (2026-11-21, through the pixx session): display
control first (set and change the mode, follow the monitor, hotplug, two
screens; the boot framebuffer stays as the fallback); then `/dev/dri/card0`
with `/dev/fb0` following the mode; then 3D through Alpine's Mesa. Approach:
don't reinvent. Linux's DRM drivers unmodified, through a LinuxKPI-style
layer as FreeBSD's drm-kmod does. Where they run (the owner, later the same
day): **in user space first**, as driver processes behind the device gate,
with a kernel backend (or loadable modules) kept possible for performance:
one layer, two backends.

**The inventory, sizes, licences, interfaces against Rainyday, user-space
ABI, the Pavilion's GPU and the steps: `docs/gpu.md`.** The sources looked
at are on plexus in `~/gpu-ref` (drm-kmod, FreeBSD's linuxkpi, a sparse
Linux 6.14), not in this tree.

Licence (the owner, 2026-11-21): GPL in one's own kernel build is fine;
the live image's kernel stays MIT-only. A GPL driver process is fine
there too.

Children to open when the work starts: the kernel pieces (PAT/WC,
`/dev/dri` forwarding, buffer handles with mmap, per-call client memory
access, fences, hotplug uevents), the LinuxKPI subset's user backend, and
bochs as a process.

Done when: on the Pavilion (`1002:665F`, Bonaire), amdgpu sets the
monitor's mode and follows a hotplug, X or Wayland runs on `/dev/dri/card0`,
and Mesa's radeonsi draws a GL test; with bochs and virtio-gpu tests for
each step in the regression suite.

## Log

- 2026-11-21: opened.
- 2026-11-21: 2026-11-21: the owner: user space first, but keep the abstraction for the kernel or modules (performance); the driver may need long-lived client memory access: docs/gpu.md now has per-call access for ioctl pointers and per-range grants (userptr) instead of the whole address space, bulk data through mapped buffers, not ioctls. Licence: GPL fine in own builds, not in the live image's kernel.
- 2026-11-21: 2026-11-21: the owner: GPU drivers with gcc for now; what pxx makes of them is a later question (tokens: this first).
- 2026-11-22: 2026-11-22: step 1 begun. (a) PAT as Linux sets it (entry 1 write-combining), /dev/fb0 mapped WC, gated BARs uncached, an invariant on every mapped page's caching bits (checked to fire); units.sh ISO=1 (a framebuffer). (b) /dev/dri forwarding, the unit CONFIG_DRI (pc only; microvm and esp32s3 build without it): dev/dri.c, include/uapi/rainyday/drihost.h. A server registers cardN and renderD(128+N), reads requests (open, release, ioctl, read, mmap), answers them; ioctl arguments copied in and out by the kernel; the client's memory through DRIHOST_ACCESS only while its ioctl is open; mmap answered with the server's own memfd or gated region, checked against its descriptors; DRIHOST_READY for poll. user/dritest (in the unit list): DRM_IOCTL_VERSION through pointers, a shared buffer, an event, an interrupted call, access after the answer refused, a server killed (ENODEV, POLLHUP), registered again, a user refused.
- 2026-11-22: step 1's kernel pieces done (30708b4 and the next commit): a gated prefetchable BAR's WC alias (the driver's VRAM; wctest on bochs-display); sysfs class/drm and dev/char/226:N under the card's PCI function (DRIHOST_DEVICE); NETLINK_KOBJECT_UEVENT with add/remove/change HOTPLUG=1 (DRIHOST_HOTPLUG) and SCM_CREDENTIALS; fences (sync_file: poll, FILE_INFO, MERGE; a dead server's fail -ENODEV), dma-bufs of the server's memfd or gated region (mmap, lseek, SYNC), fd passing during a client's ioctl (fences and buffers only, DRIHOST_GIVEFD/TAKEFD), userptr (DRIHOST_USERPTR: pinned client pages as a sealed file of the server's). Tests dritest, dribuftest, wctest. Found on the way: a memfd sealed with F_SEAL_SHRINK never freed its pages (sealtest now checks). Next: step 2 (the LinuxKPI user backend).
- 2026-11-22: radeon (drm-kmod's, unchanged) on ford's R7 360 as a process: VBIOS, firmware, GART, all rings' ring and IB tests, MSI, UVD, VCE; the bars seen on the monitor (8994d09, b7ed9fb). The bridge: drivers/gpu/host/drmhost.c serves card0 and renderD128 on /dev/dri-host (each request on a thread of its own; ioctl numbers and errnos translated; client pointers through DRIHOST_ACCESS; mmap a memfd, or VRAM through the gate's WC alias; poll state polled every 2 ms). user/kmstest, an ordinary program, sets a mode with its own mapped dumb buffers and flips with an event: tools/drmtest.sh (bochs, in precommit when drmhost is built) and on ford with radeon (the flip's event at frame 2: vblank interrupts). Next: fds through ioctls (PRIME, sync_file), DRM's wakeups instead of the poller, a console on the driver's buffer.
- 2026-11-22: The plan (agreed with the owner): first the loose ends: (1) a console on the driver's screen (the kernel draws its text console into the driver's console buffer, named by drmhost through a new dri-host ioctl), (2) DRM's wakeups instead of drmhost's 2 ms poller, (3) fds through ioctls (PRIME, sync_file: drmhost's half of GIVEFD/TAKEFD), (4) precommit and the README. Then i915, then amdgpu, nouveau last if ever; one drmhost binary per driver family. Auto graphics with the framebuffer fallback: 0065. Licences: no question (the distro compiles all on install).
- 2026-11-23: Loose ends (1)-(3) done: the console on the driver's fbdev buffer (DRIHOST_CONSOLE; on ford the console comes back 4 s after the gate takes it, and after each client), drmhost woken by DRM's selwakeup (a flip's event in 9 ms on ford), PRIME export/import by the objects themselves (VRAM buffers too). Still: fences as fds, foreign dma-bufs, exports freed with their last fd.
- 2026-11-24: Fences as fds and exports freed: descriptors in a client's ioctl are the client's, as in Linux's kernel. A number the driver gives out (get_unused_fd_flags; an atomic commit writes it into the client's memory first) is reserved in the client's table (DRIHOST_RESERVEFD: kept from open and dup2 until filled or the ioctl answered) and filled as the ioctl ends (DRIHOST_INSTALLFD): a sync_file becomes a kernel fence signaled when the driver's is; a client's fence looked up (an in-fence) becomes a stand-in fence in the server, signaled when the client's is. An exported dma-buf's last close tells the server (DRIHOST_BUFGONE), which drops the object. drmtest: an atomic out-fence, given back as an in-fence; the export dropped. Still for a second device: foreign dma-bufs imported, syncobjs as fds (not a sync_file: the number freed, logged).
- 2026-11-24: i915 builds and links (build/drmhost-i915: drm-kmod's i915 and ttm, its SRCS from its module Makefile). gcc vs clang: LinuxKPI's __is_constexpr is no integer constant expression for gcc (ours: Linux's, fbsd/linux/kernel.h); gcc 14's incompatible pointers a warning again for i915. Left out for now: OpRegion (no ACPI: the VBT only from a VBIOS; iGPUs keep theirs in the OpRegion, which the gate would have to grant), stolen memory, the GMCH of pre-gen6 (stubs panic). Waiting for an Intel box.
- 2026-11-24: Plan (owner): nouveau is a real target after amdgpu, not "if ever": open, and mode setting plus some acceleration on every NVIDIA generation (the aim is any acceleration and mode setting, not speed). From Linux's tree as bochs was (drm-kmod has none), over the same TTM and DRM core. NVIDIA's open kernel modules are the experimental path.
- 2026-11-24: Licence model (owner, via pixx): everything is compiled on the target. GPL DRM pieces travel as source, outside the MIT tree, as a build option compiled on site. Prebuilt binaries only on an explicit yes. Recorded in docs/gpu.md.
- 2026-11-24: amdgpu and nouveau build and link; neither has run on a card yet. amdgpu (build/drmhost-amdgpu, 306 PCI ids) with drm-kmod's options (DC, DC's FPU code, SI, CIK, ISP, DEBUG_FS; radeon comes first in gpud's table for SI and CIK). The kernel side gains what they need: the GPU scheduler (drm-kmod's sched_*.c), FreeBSD's sema and strnstr, the panel backlight quirks, debugfs no-ops (drm/debugfs.c, kern/machdep.c), and TTM drivers' fbdev on a memfd shadow (drm/fbdev_ttm.c), so the console moves to their screen as bochs's does. nouveau (build/drmhost-nouveau: every NVIDIA display controller) is Linux 6.14's, its Kbuild list (kbuildsrcs.sh): nouveau/include/rd-nouveau.h before each file (Linux's constants, Tegra and i2c-chip no-ops, ELF headers for GSP images), a list-based maple tree for VM_BIND regions, stub headers for what only Tegra, HMM or hwmon use, the i2c slave encoder helpers failing (nv04's TV-out chips: none), and seven patches/nouveau/ (pm_cap, drm_file's pid, alloc_workqueue's format, anon_inode, a vm_fault name clash, the bus's PCIe speed, the bit-banging delay, sensor chips skipped). The live image carries all four families and the firmware nouveau loads (GSP 535.113.01, 63 MB with its links).
- 2026-11-25: On ford, the live image with auto graphics: gpud starts radeon with the ROM from ACPI's VFCT (no GPU_ROM); console back on its screen after 9.5 s; user/gfxdemo (moving pictures, page flips on vblank) at 1680x1050, 59.9 frames a second. Seen by the owner: the monitor goes through several power states (backlight off/on) while the driver comes up. The card was not re-posted, so likely the hand-overs (radeon stopping the display controller during its MC setup, DDC probes, a full mode set by the first client). To do: compare the number of blanks with Linux on ford.
- 2026-11-25: Syncobjs as fds: a driver file the client gets that is not a fence (SYNCOBJ_HANDLE_TO_FD's) becomes an object, a dma-buf of no memory (DRIHOST_DMABUF kind DRIHOST_OBJECT: not mapped, size 0), which clients pass among themselves and give back to the server (TAKEFD: drmhost finds the file by its id); the file dropped when its last descriptor closes (DRIHOST_BUFGONE). drmtest: one open exports a syncobj, another imports it and waits; as a sync_file, signaled; the object dropped (bochs built with DRIVER_SYNCOBJ for the test: DRM core's, no driver part). Still: foreign dma-bufs (a second device's) imported.
- 2026-11-27: Step 4, Wayland: Alpine 3.24's own Weston (DRM backend, pixman renderer), seatd and eudev run unchanged on Rainyday on /dev/dri/card0 from drmhost (bochs through the gate): udev's coldplug, modetest lists the card, Weston's desktop on the screen (QEMU screendump: panel, clock, background), then kmscube draws 120 frames through GBM and EGL with Mesa's llvmpipe (kms_swrast), legacy page flips, 20-55 fps. tools/gfxroot.sh builds the root (Alpine's static apk, usermode, no root; BusyBox's links made by hand), tools/westontest.sh runs it (in precommit when the root is there). Fixed on the way: drmhost's uptime was the process's (LinuxKPI's ktime_get: DRM's vblank and flip times off by the driver's start: Weston's repaint delay 'abnormal'), now CLOCK_MONOTONIC's; drmhost's ready() unserialised: a request thread's stale 'nothing to read' could reach the kernel after the poller's newer state while the cache kept the newer one, so the client slept in poll for good (kmscube waiting for a flip event); serialised. 15 runs in a row clean after. sysrq t shows each sleeping task's syscall. Left: Xorg (modesetting), virtio-gpu (step 5).
- 2026-11-27: Step 4, X: Alpine's Xorg 21 with its modesetting driver, unchanged, on /dev/dri/card0 (drmhost, bochs through the gate), first try: an xterm and glxgears (GLX, llvmpipe, 280-380 fps) on the screen (QEMU screendump), in westontest after Weston and kmscube; gcc and pxx kernels. Step 4 done. Left: virtio-gpu (step 5).

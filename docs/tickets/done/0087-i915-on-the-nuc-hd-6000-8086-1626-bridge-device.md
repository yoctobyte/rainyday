---
id: 0087
type: bug
area: dev
prio: 1
parent: 
blocked-by:
owner:
created: 2026-12-07
summary: i915 on the NUC through drmhost: GL, Vulkan, VA-API, and what is left to close the gap with Alpine
---

# 0087 i915 on the NUC (HD 6000, 8086:1626): bridge device not found, stolen memory 0

First i915 run on real Intel hardware (intel sbc, 2026-12-07; kernel 75a184f, the live initrd's drmhost-i915; log: plexus ~/nuc-bench/2026-12-07-i915/rainyday-first-attach.txt). gpud: "drmhost-i915, as card0" then "exit 1: the card given back". The owner wants i915 working before the NUC is deployed.
- "*ERROR* bridge device not found": i915 reads the host bridge 0000:00:00.0 (8086:1604) for MCHBAR/GMCH; drmhost's PCI bus holds only the gated 00:02.0. Needs a read-only view of 00:00.0's config space, or a stand-in bridge.
- "stolen memory base 0x0, size 0x0": BSM (0x5C) and GMCH (0x50) not read from the gated function's config, or read back as zero. The RMRR 0xa3800000-0xa7ffffff (72 MiB) is mapped identity: that is the stolen range.
- IOMMU: about 17 blocked DMA reads by 00:02.0 at 0xa4000000.. (probably the GOP framebuffer scanout in stolen memory), and DMA writes to 0x0 even before the driver ran.

Done when: drmhost-i915 serves /dev/dri/card0 on the NUC and Xorg modesetting shows a picture.

## Log

- 2026-12-07: opened.
- 2026-12-07: Stolen memory: drmhost ran bsd_init (i915's module load copies the stolen base/size) before it opened the device (istolen_find): now the device first; NUC: 0xa4000000, 64 MiB. Bridge and PCH: gpud copies, as root, the host bridge (00.0) and bus 0's ISA bridge (class 0601) config, 256 bytes each, to /run/gpu/SLOT.pci/; drmhost shows them read-only on its bus (GPU_PCI_RO). NUC: bridge found, PCH found (watermarks, GMBUS, connectors). Next stop: i915's shmem GEM objects (vm_pager_allocate OBJT_SWAP): drmhost's VM has no objects yet. gputest and gpudtest PASS.
- 2026-12-07: i915 ATTACHES on the NUC (HD 6000): /dev/dri/card0 and renderD128 served, init complete (incl. __engines_record_defaults: requests run on the GPU and completed). Fixes: drmhost's VM got anonymous objects (LinuxKPI shmem files: i915's GEM objects; pages from the gate's DMA memory, one run per object for vmap, managed so put_page keeps them); physmem set from the host's RAM (i915 sized its system region 0: ENOMEM); DRM_DEBUG=mask for drm's debug. Found with gdb in the NUC's live system (apk add gdb). Not seen yet: a picture: the NUC is headless (HDMI broken, mini-DP no cable), all connectors disconnected. Clients mapping i915 objects (mmap_offset faults, vm_page_grab_iter) not done yet. gputest and gpudtest PASS.
- 2026-12-07: Clients map i915's objects: an anonymous object is now a memfd of its own (with an IOMMU: one run of bus addresses, bus_dma finds it through hc_dma_map_user's ranges; without one, the gate's DMA memory as before, not mappable by clients), so a client's mmap is that object and nothing beside it. i915's mmap offsets are its i915_mmap_offset nodes (found so; GTT type refused, WC/WB/UC/FIXED served write-back: LLC parts). drmhost raises its descriptor limit. user/i915maptest.c on the NUC: a GEM object (MMAP_OFFSET WB) and a dumb buffer each written through the mapping and read by PREAD, and PWRITE seen through the mapping; GTT refused; 3 runs, drmhost's descriptors back to 20. A crash it found: rainyday_gem_vmap took i915's nodes for GEM objects' (fixed). gputest, gpudtest PASS. Left: a picture (no monitor on the NUC); the NUC's installed initrd still has the old drmhost/gpud.
- 2026-12-07: NUC's installed image updated (intel sbc asked me to): /boot/rainyday/initrd = the Dec 6 one with only drmhost-i915 and rainyday-gpud replaced (newc entries rewritten in place, all else byte-identical; .prev kept), rainyday.elf the current gcc build. One boot: gpud serves card0 at boot, i915maptest ok. apk on the NUC's Rainyday resolves Mesa/vkmark/intel-media-driver/ffmpeg (intel sbc's GPU comparison: apk-add at test time).
- 2026-12-07: intel sbc: Vulkan (hasvk) and VA-API (iHD) clients hung, drmhost spinning. gdb: the RCU cleaner in linux_synchronize_rcu for ever. LinuxKPI's linux_rcu.c keeps per-CPU ck_epoch records guarded by critical_enter, which here (one 'CPU', many host threads) guards nothing: readers raced on the record. Replaced by drm/rcu.c (two-phase reader counters). Then vkmark failed: PRIME export of i915 objects (shmem files) went down the vmap path (EOPNOTSUPP); now exported by their memfd. NUC: vulkaninfo (BDW GT3), vainfo (iHD 26.2.1) and vkmark run; vkmark 456 against Alpine's 1586, every scene ~2.1-2.5 ms a frame (Alpine 0.3-1.2): a fixed cost per frame, next.
- 2026-12-07: vkmark's fixed cost: drmhost made a thread per request (188 us a GETPARAM round trip, steady). Now a pool of workers taking turns reading (one started when the last reader takes a request; IDLE_MAX 4 kept): 21 us. NUC vkmark 1197 (was 456; Alpine 1586). What is left is mostly ~11 ioctls a frame x 21 us (Linux: ~1-2 us each): the kernel's dri-host round trip itself.
- 2026-12-07: intel sbc's rerun on the installed image (their baseline commands, 20 s clip): vkmark 1296 (Alpine 1586, 82%), VA-API decode 27.3x (29.7x), h264_vaapi encode 4.17x (4.17x), software decode 18.6x (17.2x); no hangs. Gap only in the fast vkmark scenes (clear 1941/3271, cube 1724/2768): the per-ioctl round trip. Log ~/nuc-bench/2026-12-07-i915/rainyday-gpu-final.txt.
- 2026-12-10: Owner (via poke): i915 testing by netboot is on the NUC.
- 2026-12-12: DONE: Xorg shows a picture on the NUC. Head 90c1fd3, a full mklive build. Forced connector: video=HDMI-A-1:1920x1080MR@60e on the kernel command line; rainyday-gpud passes it to drmhost (GPU_VIDEO), which sets it as drm's kern.vt.fb.modes tunable, Linux's form. With no screen attached, the console is at 1920x1080 and vblank runs at 59.97 Hz; kmscube runs vsynced at 60 fps, legacy and atomic. Xorg modesetting with glamor (OpenGL 4.6, BDW GT3): xrandr --mode 1920x1080 works, glxgears runs at 60 fps, and an xwd screenshot shows xclock and glxgears. Fixes on the way:
  - The DRM round trip went from 27 to 6.8 us: keyed poll wakeups, wakeup_one for drmhost's readers, and no reader lock (0e629b4). vkmark 1493 vs Alpine's 1586. VA-API decode 27.2x (Alpine 29.3x, with -hwaccel_output_format vaapi), software decode 18.8x (16.8x), h264_vaapi encode 3.9x (4.17x).
  - Fine timeouts (50a8f0b). At HZ 100 every short sleep took 20 ms, which made i915's GMBUS waits slow. Now a 10 us nanosleep, futex, poll, select or sigtimedwait takes 12-17 us on the NUC (user/sleeptest).
  - drmhost runs at most 64 workers. Before the cap, 4096 threads filled the process table.
  - A call drmhost has taken is now waited for through signals; only SIGKILL gives it up (90c1fd3). Before, Xorg's signals plus libdrm's retry on EINTR queued the same GETCONNECTOR 63 times, and each probe costs about 20 ms of DP polling, so xrandr hung for minutes. Now xrandr answers in 40 ms.
  Left for other tickets: our PCI sysfs has no `driver` links (lspci -k); X starts at 1024x768 (the EDID-less fallback first in the list) until xrandr picks the forced mode.

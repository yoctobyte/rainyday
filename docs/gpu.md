# GPUs: Linux's DRM drivers on Rainyday (inventory)

An inventory, 2026-11-21, of what Linux's DRM drivers would need from
Rainyday. They would run unmodified, through a LinuxKPI-style layer, as
FreeBSD runs them (drm-kmod). It was written before the code; where things
stand now is the next section. Tickets 0064 (the drivers), 0065 (auto
graphics) and 0087 (i915 on real hardware) track it; `drivers/gpu/README.md`
is the code's own account.

The owner's order of wants:

1. Display control: set and change the mode, follow the monitor (its
   native mode, hotplug, a second screen). The boot framebuffer (GRUB/UEFI,
   `/dev/fb0`) stays as the fallback.
2. `/dev/dri/card0` (DRM/KMS), so that X, Wayland and Mesa run unchanged,
   with `/dev/fb0` following the mode (DRM's fbdev emulation).
3. 3D through Alpine's Mesa (radeonsi, iris, nouveau/NVK). Speed doesn't
   matter.

The approach: Linux's drivers unchanged, on a compatibility layer. They
run **in user space first**, as driver processes behind the device gate,
with the kernel (or loadable modules) kept possible for performance.
That's the owner's direction, 2026-11-21; `docs/design.md` had them in the
kernel.

## Where it stands (2026-12-07)

Linux's DRM drivers run as processes, unchanged, on FreeBSD's LinuxKPI
with a user-space backend of ours (`drivers/gpu`), and serve
`/dev/dri/card0` and `renderD128` through the kernel's `/dev/dri-host`
(`kernel/dev/dri.c`). One binary per family:

| binary | drivers | state |
|---|---|---|
| `drmhost` (`drmhost-radeon` on the live image) | bochs, radeon (drm-kmod) | bochs in QEMU (in precommit); radeon on an AMD Bonaire card: firmware, all rings, MSI, UVD, VCE, mode sets and page flips |
| `drmhost-virtio` | virtio-gpu (Linux 6.14, on Linux's virtio core) | QEMU, with and without VT-d; 2D only (no virgl yet) |
| `drmhost-i915` | i915 (drm-kmod) | an Intel NUC with HD 6000 (Broadwell): attaches, clients map its objects, Vulkan (hasvk), VA-API (iHD) and vkmark run (ticket 0087) |
| `drmhost-amdgpu` | amdgpu with DC (drm-kmod) | builds and links; not run on a card yet |
| `drmhost-nouveau` | nouveau (Linux 6.14; GSP 535.113.01 firmware) | builds and links; waits for an NVIDIA card |

On them, unchanged from Alpine: Xorg with its modesetting driver, Weston
(seatd, eudev), Mesa (llvmpipe through GBM and EGL, kmscube, glxgears),
libdrm's modetest; GNOME's gdm and gnome-shell from Arch in QEMU (ticket
0070). `tools/drmtest.sh`, `westontest.sh` and `gpudtest.sh` check bochs
and virtio-gpu in QEMU.

What the kernel gives the driver process (step 1 below, all done): PAT
and write-combining, `/dev/dri` forwarding with per-call client memory
access, sysfs and hotplug uevents, fences (`sync_file`), dma-bufs,
syncobjs and descriptors passed through ioctls, userptr, the console and
`/dev/fb0` on the driver's console buffer; and in the gate, for display
devices: a write-combining VRAM alias, the legacy VGA ports (region 8),
Intel's OpRegion read-only (region 9), and the DMAR's reserved ranges
(Intel's stolen memory) mapped one to one under VT-d.

What i915 on the NUC needed beyond that: read-only copies of the host
bridge's and the PCH's configuration space, which `rainyday-gpud` makes
and drmhost shows on its bus (`GPU_PCI_RO`); the stolen memory found from
the device before the driver starts; GEM objects as memfds of their own,
which clients map and PRIME exports; our own RCU (`drivers/gpu/drm/rcu.c`:
LinuxKPI's assumes one thread per CPU and raced across drmhost's host
threads); and a pool of worker threads in drmhost instead of a thread per
request (188 µs a round trip before, 21 µs after).

Measured on the NUC against Alpine on the same machine (ticket 0087):
vkmark 1296 against 1586 (82%), VA-API H.264 decode 27.3x realtime
against 29.7x (92%), encode 4.17x against 4.17x. What is left is the
per-ioctl round trip (about 21 µs; Linux: 1-2 µs), seen only in vkmark's
fastest scenes.

`rainyday-gpud` picks the driver for each card at boot and falls back to
the firmware's framebuffer (`docs/live.md`). The licence question is
settled in `PROVENANCE.md` (below).

## In short

- **It can be done, and FreeBSD shows how:** drm-kmod runs i915, amdgpu
  and radeon from Linux 6.14 on LinuxKPI. Its headers cover nearly
  everything those drivers include (see the header table below).
- **One layer, two backends.**
  - In a process, LinuxKPI sits on pthreads, timerfd and the gate. That
    avoids what the kernel lacks for in-kernel DRM: kernel threads,
    timers, RCU, and sleeping locks under the big kernel lock with
    interrupts off.
  - A kernel backend for the same layer stays possible.
- **The kernel work is then smaller and well defined:** `/dev/dri`
  forwarding, buffer handles mapped into clients, write-combining (PAT),
  fences, per-call client memory access, and hotplug uevents. It sits in
  the isolation core.
- **It's big:** the DRM core and its helpers (with TTM, the GPU scheduler
  and dma-buf) are about 117k lines, twice the whole Rainyday kernel
  (58.6k). amdgpu with its display code is over 800k more. In a process,
  none of that is kernel code.
- **Licensing:**
  - A kernel with DRM in it would be GPL-2 (dma-fence, dma-buf,
    sync_file, the GEM shmem helper, `drm_managed` and `drm_sysfs` are
    GPL-only).
  - The owner's decision: fine for one's own builds, but not in the live
    image's kernel.
  - A GPL driver process on the MIT kernel is fine, so the live image can
    have GPU drivers in user space.
  - How they reach a machine (the owner, 2026-12-07; `PROVENANCE.md`):
    built on site from source, or shipped built with their complete
    corresponding source on the same image, the way distributions ship
    gcc. Never built into or for the kernel. The live image carries the
    drmhost binaries but not yet their source (ticket 0088).
- **The smallest provable first step** is Linux's `bochs` driver (QEMU's
  standard VGA), as a process: 810 lines on the DRM core and the GEM shmem
  helper, with no TTM, no firmware, no IRQs and no DMA.

## The first AMD test machine (an HP Pavilion)

From Rainyday's own hardware report (`rainyday.report`, 2026-11-21):

| PCI | what | driver |
|---|---|---|
| 01:00.0 `1002:665F` (sub `1043:0496`) | ASUS Radeon R7 260X: Bonaire, GCN 1.1 (Sea Islands, "CIK") | amdgpu or radeon (both list it) |
| 01:00.1 `1002:AAC0` | its HDMI audio | (HD Audio, later) |
| the A10-7800's own Radeon R7 (Kaveri) | not on the bus: off while the card is in | |
| 05:00.0 `168C:0032` | Qualcomm Atheros AR9485 Wi-Fi | (not a GPU) |

- **Which driver:** on Linux 6.14 both claim `0x665F`. amdgpu takes CIK
  only when radeon isn't built (`amdgpu_cik_support` defaults to 1 then)
  or when booted with `amdgpu.cik_support=1`. **amdgpu alone is the target:**
  it is the driver Mesa's radeonsi and RADV (Vulkan) want, and radeon then
  isn't needed at all.
- **Display:** AMD's DC code (DCE 8).
- **Firmware:** 12 files, `amdgpu/bonaire_{ce,me,mec,mc,pfp,rlc,sdma,sdma1,smc,k_smc,uvd,vce}.bin`
  (linux-firmware, Alpine's `linux-firmware-amdgpu`).
- **Screen:** UEFI gave 1680×1050, the monitor's native size, with the
  EDID. Today's fallback works there.

## Sources looked at

Reference checkouts, kept outside this tree:

- `drm-kmod`: FreeBSD's port (master 98be24d, 2026-11-18), Linux 6.14
  (`LINUXKPI_VERSION 61400`). It has i915, amdgpu, radeon, TTM, the
  scheduler, dma-buf, and its own headers (BSD-2), with GPL-only headers
  in `linuxkpi/gplv2/` (dma-buf, sync_file).
- `freebsd-src/sys/compat/linuxkpi`: LinuxKPI itself. The implementation
  (`common/src`) is 32.9k lines and the headers 40.7k, all BSD-2 except
  a few MIT or dual-licensed files. The 802.11, USB, skbuff and netdev
  parts aren't needed for DRM.
- `linux-6.14` (sparse): the drivers drm-kmod doesn't have: **nouveau, xe,
  bochs, virtio-gpu, vmwgfx**.
- NetBSD's `sys/external/bsd/drm2/linux` is a second reference (not
  fetched; the NetBSD tree used here is the rump one).

## Sizes and licences (Linux 6.14, .c and .h lines)

| part | lines | licences (SPDX tags; many MIT files have the MIT text instead) |
|---|---|---|
| DRM core (`drm/*.c,h`) | 76k | MIT, GPL-2.0, GPL-2.0+, dual |
| display helpers (DP, HDMI, EDID helpers) | 19k | mostly MIT |
| TTM | 10k | GPL-2.0 OR MIT |
| GPU scheduler | 2.5k | MIT (text) |
| dma-buf, dma-fence, sync_file | 10k | **GPL-2.0-only** (the core of it) |
| bochs | 0.8k | **GPL-2.0-or-later** |
| virtio-gpu | 6k | GPL-2.0 and MIT |
| i915 | 400k | MIT (17 GPL files: GVT) |
| xe | 93k | MIT, some GPL-2.0 |
| amdgpu + DC display + pm + kfd | ~0.9M of .c/.h, plus ~5M lines of generated register headers | MIT |
| radeon | 195k | MIT |
| nouveau | 215k | MIT |
| LinuxKPI (FreeBSD) | 74k | BSD-2 |

**The GPL-only files on every driver's path:** `dma-buf.c`, `dma-fence.c`,
`dma-fence-array.c`, `dma-fence-chain.c`, `sync_file.c`,
`drm_gem_shmem_helper.c`, `drm_managed.c`, `drm_sysfs.c`,
`drm_gem_framebuffer_helper.c`, `drm_gem_atomic_helper.c`,
`drm_gem_vram_helper.c`, `drm_lease.c`.

**What that means here.** Rainyday is MIT and one static kernel, with no
modules. A kernel built with DRM in it is a combined GPL-2 work, and
handing it to others means offering its source.

**The owner's decision (2026-11-21): not a problem.** Whoever builds their
own kernel may put GPL code in it. The live image's kernel stays MIT-only.
The DRM sources stay outside the MIT tree, as the NetBSD rump sources do,
and are brought in by a build option.

A GPL driver *process* on the MIT kernel is fine, so with the user-space
backend (below) the live image can drive GPUs too. Loadable modules
(FreeBSD's way) stay a possible later piece, mainly for performance.

NVIDIA's closed driver is out of scope, as asked.

## The headers: what LinuxKPI already covers

The `<linux/…>`, `<asm/…>` and `<acpi/…>` headers each part includes,
checked against FreeBSD's LinuxKPI and drm-kmod's own headers:

| part | headers | missing | the missing ones, and why they don't matter yet |
|---|---|---|---|
| DRM core and helpers | 158 | 12 | cma, dma-heap, udmabuf, gpio, of_graph, spi, pm_domain, memfd, hugetlb, uio (ARM boards, dma-heaps) |
| bochs | 5 | 0 | |
| virtio-gpu | 22 | 6 | **the whole Linux virtio bus** (virtio.h, virtio_ring.h, virtio_config.h, …) |
| i915 | 201 | 9 | vfio, mdev, kvm_page_track (GVT, off), gpio, pinctrl (Atom boards) |
| xe | 107 | 8 | small ones (align, mempool, pagewalk, rtc, sysctl, intel_vsec) |
| amdgpu | 148 | 8 | migrate, device_cgroup, kfd_sysfs, mce (KFD compute and SVM, which can be off) |
| radeon | 66 | 4 | PowerMac only |
| nouveau | 72 | 7 | clk, reset (Tegra), migrate, rmap (SVM), mxm-wmi |

So for display and for Mesa's graphics, the headers are there. The
compute and SVM parts (amdkfd, nouveau's SVM, which need HMM and page
migration) can stay off.

## The interfaces, against Rainyday

How often each part calls each family (call sites in .c files), and where
Rainyday's kernel stood on 2026-11-21. What is "missing" below is what an
in-kernel backend would need; the user backend (step 2) supplies it inside
the driver process instead. (The kernel has had threads of its own since,
for the ESP32-S3's Wi-Fi library.)

| family | core | i915 | xe | amdgpu | radeon | nouveau |
|---|---|---|---|---|---|---|
| memory (kmalloc, vmalloc, pages, kmap) | 608 | 876 | 263 | 2617 | 326 | 687 |
| ioremap, write-combining, PAT | 28 | 63 | 3 | 15 | 15 | 14 |
| scatterlists | 45 | 243 | 22 | 28 | 3 | 24 |
| dma-mapping, IOMMU | 28 | 28 | 13 | 45 | 9 | 57 |
| locks (spin, mutex, ww_mutex, rwsem, seqlock) | 950 | 1860 | 684 | 2172 | 374 | 619 |
| atomics, barriers, bitops, kref | 325 | 962 | 125 | 549 | 117 | 144 |
| RCU | 45 | 179 | 4 | 74 | 0 | 13 |
| workqueues, kthreads, tasklets | 108 | 348 | 96 | 311 | 52 | 49 |
| timers, delays, ktime | 44 | 400 | 56 | 992 | 356 | 128 |
| wait queues, completions | 88 | 97 | 43 | 38 | 29 | 25 |
| PCI, MSI, IRQs | 2 | 125 | 75 | 184 | 105 | 78 |
| I2C, DDC, EDID, DP aux | 1117 | 456 | 0 | 537 | 69 | 88 |
| ACPI, backlight, DMI | 16 | 30 | 1 | 51 | 28 | 41 |
| firmware loading | 4 | 12 | 3 | 12 | 74 | 17 |
| dma-buf, dma-fence, syncobj | 1414 | 279 | 245 | 437 | 36 | 64 |
| shmem, mmap into clients, user pages | 36 | 99 | 13 | 24 | 6 | 14 |
| runtime PM, switcheroo | 8 | 37 | 25 | 315 | 78 | 81 |
| debugfs, sysfs | 84 | 160 | 117 | 837 | 40 | 19 |
| inline asm | 2 | 4 | 0 | 0 | 0 | 0 |

(bochs calls none of these directly: all of it goes through the DRM
core's helpers.)

Per family, what Rainyday has, what maps onto it, and what's missing:

- **Memory.**
  - Have: `kmalloc`, `vmalloc`, the page allocator (`mm/pmm.c`), and
    `ioremap` (`arch/x86_64/vm.c`).
  - Maps cleanly: kmalloc, kcalloc and kvmalloc onto ours; `alloc_page`
    and `struct page` onto pmm. LinuxKPI's `struct page` is FreeBSD's
    `vm_page`, so ours needs a small `struct page` array, or an address
    used as the page.
  - Missing: `kmap` and `vmap` of arbitrary pages (an easy vmalloc-style
    mapping); shrinkers (memory pressure, can be no-ops at first).
- **Write-combining and PAT: missing.**
  - `ioremap` maps uncached (PWT|PCD) and the PAT MSR is never set.
  - DRM needs `ioremap_wc`, `arch_phys_wc_add`, `set_pages_wc`, and
    `pgprot_writecombine` for mapping VRAM and GTT into clients.
  - This is a kernel piece of its own. Setting PAT entry 1 to WC also
    speeds up `/dev/fb0` today, when it is mapped WC instead of uncached.
- **Scatterlists:** pure data structures; take LinuxKPI's.
- **dma-mapping and the IOMMU.**
  - Kernel drivers run in VT-d pass-through today (AHCI, NVMe).
  - The device gate's domain API (`iommu_domain_new`, `iommu_map`,
    `iommu_attach`) is there. `dma_map_sg` could map into a domain of the
    GPU's own, so the GPU reaches only its buffers. That's better than
    Linux's default, and it fits the isolation goal.
  - The Pavilion has no IOMMU (AMD-Vi isn't supported; see 0063's log).
    There it's pass-through, and the GPU reaches all memory.
- **Locks: the main conflict.**
  - Rainyday has one big kernel lock: one CPU in the kernel at a time,
    with interrupts off in the kernel. There are no spinlocks or mutexes
    in the kernel at all.
  - Mapped as Linux's old BKL was: spinlocks become no-ops (plus
    irqsave), and a mutex becomes a sleeping lock that gives up the BKL
    while it sleeps. ww_mutex (the reservation locks) and rwsem are
    built on that mutex, and LinuxKPI has ww_mutex.
  - What's missing is a way for kernel code to sleep in the middle of a
    function. Processes can sleep in the kernel; there's nothing
    process-less that can.
  - Long holds: link training and mode sets `msleep` for tens to
    hundreds of milliseconds. Each must sleep and release the lock, or
    the whole machine stops.
- **Atomics, barriers, bitops, kref:** compiler builtins plus LinuxKPI's
  headers.
- **RCU: missing.**
  - With one CPU in the kernel at a time, `rcu_read_lock` is nearly a
    no-op, and `synchronize_rcu` waits until every CPU has left the
    kernel once.
  - `call_rcu` and `kfree_rcu` become deferred work. dma-fence relies on
    RCU.
- **Workqueues and kthreads: missing.**
  - All there is today is `defer_register` (32 slots of deferred work, run
    by the scheduler).
  - DRM needs real kernel threads: drm_sched runs one per ring, amdgpu a
    dozen workqueues, atomic commits are queued as work, and hotplug has
    its own work.
  - Needed: kernel-mode tasks, scheduled like processes and able to sleep.
    Workqueues and delayed work are then a thread per queue.
- **Timers: missing.**
  - Only the scheduler tick exists. There are no callback timers, no
    hrtimers, and no `msleep` that sleeps.
  - Needed: one-shot timers with a callback (run as deferred work),
    `jiffies` and `ktime`, `msleep` and `usleep_range` that sleep, and
    `udelay` (already there as `delay_us` in acpi.c).
  - hrtimers: amdgpu uses one for its software vblank; it can run on the
    same timers, more coarsely.
- **Wait queues and completions.** Rainyday has `sleep` and `wakeup` on
  processes (`proc.c`). `wait_event_timeout` needs the timers above. Fence
  waits come from user space (in ioctls) and from kernel threads.
- **PCI, MSI, IRQs.**
  - Have: config space, BARs, `pci_msix`, `pci_irq`, `pci_claim`, FLR.
  - Missing: more than one MSI-X vector (amdgpu uses one, which is
    fine), handlers that take an argument (ours take none), threaded IRQs
    (as kthreads), the VGA arbiter (`vgaarb`, a stub for one GPU), and
    PCI ROM reading (the ATOM BIOS: amdgpu reads it from the ROM BAR, or
    from ACPI VFCT on UEFI).
- **I2C, DDC, EDID.** Missing as a bus. DRM brings its own I2C-over-DDC
  (bit-banged) and DP aux. LinuxKPI has `linux_i2c.c` and `linux_i2cbb.c`,
  which can be taken as they are.
- **ACPI and backlight.**
  - Rainyday has its own AML interpreter (`kernel/acpi`, with `_PTS` and
    `_S5` in use).
  - Needed: `acpi_evaluate_object` for `ATIF`/`ATCS` (AMD), `_DSM`
    (Intel/NVIDIA), `_ROM`, VFCT (the video BIOS on UEFI), and a backlight
    class (laptops).
  - That's a small layer over `acpi_ns`/`aml`, and on a desktop it's
    optional.
- **Firmware loading: missing.**
  - `request_firmware` reading `/lib/firmware/…` through the VFS, so the
    blobs ride in the live image or on the disk. That's simple.
  - The catch is ordering: amdgpu loads its firmware at probe, which
    must then come after the root filesystem (or the initramfs) is up.
- **dma-buf, dma-fence, sync_file, syncobj.**
  - Missing. They're DRM's own GPL code, run as it is, on the pieces
    above.
  - A dma-buf is a file: Rainyday's file layer needs a new file kind with
    its own `mmap` and `poll`. The `fs/event.c` and `pidfd.c` files are
    precedents.
- **shmem and mmap into clients.**
  - GEM objects are shmem files (`shmem_file_setup`), and their pages are
    faulted into clients (`vmf_insert_pfn`, `vm_insert_page`) with WC
    attributes.
  - Rainyday has `memfd` and ramfs, and `mm/uvm.c` (user mappings).
    Missing: a page-fault hook for driver mappings (`vm_operations_struct
    .fault`), `unmap_mapping_range` (for evicting a BO), and the WC flag.
    This is the largest new piece in mm, and it sits in the isolation
    core: it gets the same checks as `vfio.c`.
- **Runtime PM: stubs.** Devices stay on. amdgpu's BACO (runtime power-off)
  stays off.
- **debugfs and sysfs.**
  - debugfs can be stubs, though it's useful for debugging later.
  - sysfs: Rainyday has `/sys/bus/pci/devices`, `/sys/class`,
    `/sys/dev/char` and `uevent` files (`fs/sysfs.c`). DRM adds
    `/sys/class/drm/card0`, `card0-DP-1/{status,modes,edid,enabled}`, and
    `renderD128`.
  - Missing: hotplug uevents (netlink `KOBJECT_UEVENT`, `HOTPLUG=1`), which
    compositors use to see a monitor come and go.
- **The console handover.**
  - Have: `dev/fb.c` (the loader's framebuffer, `/dev/fb0`, and the
    console on it).
  - When a DRM driver binds, it removes conflicting framebuffers
    (`drm_aperture`). `fb.c` must let go of the hardware, and the console
    must move to DRM's fbdev emulation, which provides `/dev/fb0` at the
    new mode. LinuxKPI's `linux_aperture.c` handles the DRM side.
  - Fallback: with no DRM driver (or `nomodeset`), today's path stays as
    it is. The owner has a laptop that needs exactly that.
- **Inline asm:** six uses in all (cache flushes, `clflush`, `wbinvd`).
  LinuxKPI has them as functions.

## User space: what libdrm, Mesa, X and Wayland expect

- **Device nodes:** `/dev/dri/card0` (char major 226, minor 0) and
  `/dev/dri/renderD128` (minor 128). Render nodes are what Mesa opens for
  3D without being DRM master.
- **ioctls:** 112 in the core (`drm.h`) plus each driver's (amdgpu 16,
  i915 62, nouveau 13, radeon 42, xe 12). DRM's own `drm_ioctl.c` does the
  dispatch; Rainyday's job is to route the file's `ioctl`, `mmap`, `poll`
  and `read` (vblank and flip events) to it.
- **sysfs:** libdrm's `drmGetDevice2` follows `/sys/dev/char/226:N/device`
  to the PCI device, and reads its `uevent` (PCI_SLOT_NAME), `vendor`,
  `device`, `subsystem_vendor`, `subsystem_device`, `revision` and
  `config`. Rainyday's sysfs has most of this for PCI already; check
  `revision` and `config`.
- **udev:** X's modesetting driver, Weston and wlroots find GPUs through
  libudev (eudev on Alpine): it enumerates `/sys/class/drm`, and listens
  for `change` uevents for hotplug. mdev (busybox) makes the nodes from
  sysfs `uevent`.
- **Seats:** Wayland compositors want libseat (seatd works without logind)
  for DRM master and input. That's user space, no kernel work.
- **Mesa:** on the Pavilion, radeonsi (GL) and RADV (Vulkan), on amdgpu.
  In QEMU with virtio-gpu and virglrenderer on the host, Mesa's virgl,
  which is a 3D test without real hardware.

## Toolchain

- **gcc first.** The trees are written for gcc and clang: GNU statement
  expressions, `typeof`, `__builtin_*`, `__attribute__((cleanup))`
  (`guard()` in 6.x), `_Generic`, zero-length arrays, and the
  `static_call` and jump labels that LinuxKPI turns into plain calls.
- **The owner, 2026-11-21: the GPU drivers are built with gcc for now;
  pxx is a question for another time,** so as not to spend effort there
  first. (Still what drivers/gpu/Makefile does.)
- **pxx builds them too, since 2026-12-03** (done on pxx's side, its
  ticket feature-nodisx-linux-gpu-drivers-built-by-pxx): all the C of
  every drmhost program compiled by pxx, with gcc linking and its libc
  and libpthread. In QEMU, on a pxx-built kernel, bochs and virtio pass
  `tools/drmtest.sh`; i915, nouveau and amdgpu start as gcc's do, with no
  card there to drive. Not tried on a real card. pxx needs `-msse2`
  beside `--freestanding` for amdgpu's display code, which uses floating
  point.

## Where the drivers run: user space first, the kernel kept possible

**The owner's direction (2026-11-21):**

- User space first. It keeps about 1M lines out of the kernel (a crashed
  driver is a restartable process; with an IOMMU, the GPU's DMA stays in
  the driver's memory), and it keeps the kernel MIT.
- Performance is the other side of that. The drivers may later go into
  the kernel after all, or into loadable modules. So **the abstraction is
  kept for both**, as rump's drivers already run in the kernel or as a
  process.

### One layer, two backends

- The Linux drivers sit on one LinuxKPI: its headers (BSD-2), plus the
  pure data-structure files as they are (idr, xarray, radix, scatterlist,
  seq_file, i2c-bitbang, hdmi).
- LinuxKPI's own `.c` files are not ported as they are. They're written on
  FreeBSD's kernel (vm_page and vm_object, busdma, taskqueue, sx/mtx,
  sleepq, callout, devfs, sysctl: 431 calls into `vm_*` alone).
- Under it, one of two backends:
  - **user** (first): kthreads and workqueues as pthreads, timers through
    timerfd, locks as pthread mutexes and real spinlocks, RCU as a simple
    grace period. IRQs come as an eventfd and BARs are mmapped, all
    through the device gate, as rumpnic does today. Pages come from the
    gate's DMA memory or memfds. The firmware is a file the process
    reads.
  - **kernel** (later, if performance asks for it): the kernel pieces in
    the step list below (kernel threads, timers, RCU, sleeping locks
    under the big kernel lock).
- Moving from one to the other means swapping the backend, not the
  drivers.

### What the kernel provides the driver process

This is new kernel work in the isolation core. The buffer and fence
objects in (2) and (3) would serve an in-kernel DRM too.

1. **`/dev/dri/card0` and `renderD128`, forwarded.** open, ioctl, poll,
   read (DRM's events: vblank, flip done) and close go to the driver
   process as requests, a bit like CUSE.
2. **Buffer handles and mmap.**
   - The driver tells the kernel which pages back each buffer: a memfd
     (system memory) or a range of the VRAM BAR.
   - A client's `mmap` of a DRM offset is mapped by the kernel straight to
     those pages, write-combined where asked. That needs PAT, a kernel
     piece that also speeds up `/dev/fb0` today.
   - Pinned at first: no eviction, and no page faults through the driver.
   - This overlaps with ticket 0058 (opaque buffer handles).
3. **Fences and dma-buf across processes.**
   - A dma-buf is the buffer handle as a file, passed over Unix sockets
     between client and compositor.
   - A fence is a small kernel object the driver signals (from its IRQ
     thread) and clients poll, as a `sync_file`.
4. **Client memory, three ways:**
   - **Bulk data never goes through an ioctl.** A frame's pixels, a
     software video decoder's output and a GL app's vertex data are
     written by the client into a buffer it has mapped (2). Wayland's
     shm buffers are memfds shared with the compositor. The per-frame
     ioctls are small ("show buffer 7", "run this command batch").
   - **Per call:** for ioctls that carry pointers (mode lists, amdgpu's
     command-submission chunks), the kernel records "this driver is
     serving client X's call" while the call is open. The driver reads
     and writes through a `process_vm_readv`-style call that works only
     on that client, and only then. There's nothing to map or unmap: one
     flag in the request, then a copy.
   - **Long-lived, per registered range:** userptr (amdgpu, i915), where
     the GPU uses memory the client allocated itself. The client
     registers the range once, and the kernel pins those pages and maps
     them for the driver and into the GPU's IOMMU domain.
   - Not given: permanent access to all of each client's memory. That
     would give a million-line driver read and write over every graphics
     program's memory. An in-kernel driver has that anyway; user space is
     where it can be avoided.
5. **Hotplug uevents** (netlink), needed either way.

**The cost, estimated** (measured since: about 21 µs a forwarded ioctl on
an Intel NUC, with drmhost's worker pool; see "Where it stands"):

- A forwarded ioctl is two process switches plus a small copy, on the
  order of 10 µs.
- A GL frame takes a handful to a few dozen ioctls, since Mesa batches.
  That's well under 1 ms out of 16.7 ms at 60 fps.
- Where it would really cost: the extra hop when a GPU interrupt wakes a
  waiting client, and page faults on buffer mappings, avoided by pinning
  and mapping up front.
- If it's too slow: the kernel backend, with the same drivers.

**Rough edges:**

- Once the driver has set its own mode, a kernel panic no longer reaches
  the screen (the serial line still works).
- The driver's crash or restart means a GPU reset and a new mode set; the
  console comes back after that.

## Steps, smallest first

Each step ends in a test in the regression suite.

0. **Owner's decisions, taken 2026-11-21:**
   - The licence: no GPL in the live image's kernel; own builds may have
     it.
   - User space first, the kernel kept possible.
   - Then still open: an Intel machine for i915 (since found: an Intel
     NUC, ticket 0087).
1. **Kernel pieces for the driver process,** each testable alone:
   - PAT with write-combining, and `/dev/fb0` mapped WC (faster right
     away).
   - `/dev/dri` forwarding.
   - Buffer handles with mmap into clients.
   - Per-call client memory access.
   - Netlink hotplug uevents (mdev can use them too).

   Tests: a toy driver process serving a fake `/dev/dri`, and a client
   mapping a buffer.

   **Done (2026-11-22), all of it in the unit `CONFIG_DRI` (pc only) but
   the uevent socket:**
   - PAT (entry 1 WC, as Linux); `/dev/fb0` write-combining; a gated
     device's prefetchable BAR also at a WC alias (region index 0x20+i,
     `include/uapi/rainyday/vfio_wc.h`): the driver's own VRAM mapping.
     The invariants check each mapped page's caching bits. Test: wctest
     (QEMU's bochs-display gated).
   - `/dev/dri` forwarding (`kernel/dev/dri.c`, `rainyday/drihost.h`).
     Test: dritest.
   - sysfs: `class/drm/cardN`, `renderD(128+N)`, `dev/char/226:N`, under
     the card's PCI function when the server names its gated device
     (`DRIHOST_DEVICE`), with `device`, `subsystem`; PCI functions gained
     `revision` and `subsystem` (libdrm's `drmGetDevice2`).
   - Hotplug uevents: `NETLINK_KOBJECT_UEVENT` sockets, group 1 from the
     kernel (with `SCM_CREDENTIALS`, as libudev wants), add and remove
     for each node, change with `HOTPLUG=1` (`DRIHOST_HOTPLUG`); a root
     process may send to the groups (udevd).
   - Fences (sync_file: poll, `SYNC_IOC_FILE_INFO`, `SYNC_IOC_MERGE`),
     dma-bufs (of the server's memfd or gated device: mmap, lseek,
     `DMA_BUF_IOCTL_SYNC`), passed between server and client during the
     client's ioctl (`DRIHOST_GIVEFD`, `DRIHOST_TAKEFD`: these two kinds
     only); a server's end fails its unsignaled fences.
   - userptr: `DRIHOST_USERPTR` pins a range the client's call names and
     gives the server a sealed file of those pages (read-only unless
     asked). Pinned, a fork of the client does not take the pages from
     it. Caveat: as with Linux's userptr, a client that unmaps the range
     and maps something else there keeps the server on the old pages.
   Tests: dritest, dribuftest, wctest. Syncobjs are the server's own
   (handles in its ioctls; exported as sync_files).
2. **The LinuxKPI subset, user backend:** slab, page, scatterlist, idr and
   xarray, work, kthread, timer, wait, mutex and ww_mutex, RCU, PCI
   through the gate, IRQ through eventfd, firmware. Test: a unit program
   that exercises them.
   **Done (2026-11-22):** `drivers/gpu/kern` under drm-kmod and LinuxKPI;
   `make ktest`, 31 checks under load. RCU replaced by our own
   (`drm/rcu.c`, 2026-12-07).
3. **The first proof: DRM core + GEM shmem + bochs as a process, in QEMU
   (`-vga std`).**
   - bochs draws into memfd-backed buffers and copies the damage into the
     VRAM BAR: no IRQs, no DMA, no fences yet.
   - `/dev/dri/card0` appears, and libdrm's `modetest` lists the connector
     and its modes.
   - Two mode sets (1024×768, then 1280×800), each checked by QMP
     `screendump`.
   - `/dev/fb0` follows the mode, the console hands over from the boot
     framebuffer, and `nomodeset` (or no driver process) keeps today's
     path.
   - **The ioctl round trip measured** here.
   **Done (2026-11-22/23):** bochs as a process; drmhost serves it to
   ordinary clients (`tools/gputest.sh`, `tools/drmtest.sh`).
4. **X and Wayland on bochs:** Xorg's modesetting driver and a Wayland
   compositor (Weston with the pixman renderer), with libudev and seatd.
   Test: a screendump of the desktop.
   **Done (2026-11-27):** Weston, kmscube, Xorg with an xterm and glxgears
   (`tools/westontest.sh`).
5. **virtio-gpu in QEMU:** the Linux virtio bus in the process, over the
   gate, and fences. With virgl, Mesa's 3D runs in QEMU, so 3D can be
   tested before real hardware.
   **Done without virgl (2026-11-27):** `drmhost-virtio`, with and without
   VT-d; Weston and Xorg on it. virgl is still to do.
6. **amdgpu on the Pavilion:**
   - TTM, drm_sched, the 12 Bonaire firmware files, the ATOM BIOS (VFCT),
     DC display, MSI through the gate.
   - Modesetting first; then GL through radeonsi; then Vulkan through
     RADV.
   - Test: the test machine's `rainyday.run` hook, with a report back.
   - Without an IOMMU there, the driver is trusted (CAP_SYS_RAWIO, as
     rumpnic is now).
   **Since:** radeon runs there instead (mode sets, page flips, the
   console on its screen); amdgpu builds and links but has not run.
7. **i915** (an Intel machine), then **nouveau**, then **xe**. **Since:**
   i915 on an Intel NUC (HD 6000), with Vulkan and VA-API; nouveau builds
   and links; xe not begun.
8. **If performance asks for it:** the kernel backend (kernel threads,
   callback timers, a sleeping `msleep`, RCU, sleeping locks under the big
   kernel lock), or loadable modules. The drivers stay as they are.

Each step stands on its own. Step 1 is kernel work in Rainyday's style
(and in the isolation core: checked as `vfio.c` is). Step 3 is the first
DRM code.

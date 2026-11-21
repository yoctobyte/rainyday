# GPUs: Linux's DRM drivers on Rainyday (inventory)

An inventory, 2026-11-21, of what Linux's DRM drivers would need from
Rainyday. They would run unmodified, through a LinuxKPI-style layer, as
FreeBSD runs them (drm-kmod). No code yet; ticket 0064 tracks it.

The owner's order of wants:

1. Display control: set and change the mode, follow the monitor (its
   native mode, hotplug, a second screen). The boot framebuffer (GRUB/UEFI,
   `/dev/fb0`) stays as the fallback.
2. `/dev/dri/card0` (DRM/KMS), so that X, Wayland and Mesa run unchanged,
   with `/dev/fb0` following the mode (DRM's fbdev emulation).
3. 3D through Alpine's Mesa (radeonsi, iris, nouveau/NVK). Speed doesn't
   matter.

The approach, as `docs/design.md` already has it: Linux's drivers unchanged,
on a compatibility layer, in the kernel.

## In short

- **It can be done, and FreeBSD shows how:** drm-kmod runs i915, amdgpu
  and radeon from Linux 6.14 on LinuxKPI. Its headers cover nearly
  everything those drivers include (see the header table below).
- **The work is on Rainyday's side.** The kernel has no kernel threads, no
  timers, no RCU, no write-combining, and it runs with interrupts off,
  one CPU at a time. DRM's drivers need all of those. Each is a kernel
  piece that can be built and tested alone, before any DRM code arrives.
- **It's big:** the DRM core and its helpers (with TTM, the GPU scheduler
  and dma-buf) are about 117k lines, roughly twice the whole Rainyday kernel
  (58.6k). amdgpu with its display code is over 800k more. All of it would
  be kernel code with DMA, outside the ~4k-line isolation core (umbrella
  0051).
- **Licensing: a kernel with DRM in it is GPL-2.** The large drivers are MIT,
  but dma-fence, dma-buf and sync_file, the GEM shmem helper, `drm_managed`
  and `drm_sysfs` are GPL-only, and every GPU driver needs them. FreeBSD
  keeps those parts in separate modules; Rainyday has no modules (the
  owner's decision: see below).
- **The smallest provable first step** is Linux's `bochs` driver (QEMU's
  standard VGA): 810 lines on the DRM core and the GEM shmem helper, with
  no TTM, no firmware and no interrupts.

## The Pavilion (fordprefect)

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

On plexus in `~/gpu-ref`, not in this tree:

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
  fetched; NetBSD's tree on plexus is the rump one).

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
modules. A kernel built with DRM is a combined GPL-2 work, and handing it
to others means offering its source. **The owner's call**, and the choices
are:

- (a) DRM as a build option. The GPL sources stay outside the MIT tree (as
  the NetBSD rump sources do, in a payload directory), and a kernel built
  with them is GPL-2.
- (b) Loadable kernel modules, as FreeBSD does. Those are a new and large
  piece of the kernel.
- (c) MIT rewrites of the GPL-only parts. dma-fence and sync_file are
  small, but bochs and the GEM helpers would follow. FreeBSD doesn't do
  this: drm-kmod builds Linux's GPL dma-buf as a module of its own.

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
Rainyday stands:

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
- **pxx later.** It has compiled NetBSD's rump kernel (471 files) and runs
  it (ticket 0050). DRM's code is similar C, with more of GNU's
  extensions (`cleanup` in particular). A trial compile of drm-kmod's
  objects through `tools/rump-pxx/pxxcc.py`, as for rump, is the way to
  find out.

## Where the layer runs

`docs/design.md` puts GPU drivers in the kernel, and the owner chose that
again. For the record: the same layer could later run DRM in a process,
as rumpnic does for NetBSD's NIC drivers. That process would get the GPU
through the device gate, and the kernel would forward `/dev/dri`'s calls
to it. GEM mmap and dma-buf between processes make that much harder than
for a NIC, so it isn't the first step. Written against Rainyday's own
interfaces, a kernel LinuxKPI doesn't rule it out.

**How to build the layer:**

- Not by porting LinuxKPI's `.c` files as they are. They're written on
  FreeBSD's kernel (vm_page and vm_object, busdma, taskqueue, sx/mtx,
  sleepq, callout, devfs, sysctl: 431 calls into `vm_*` alone), so they
  would need an imitation of FreeBSD's kernel underneath.
- Instead: LinuxKPI's headers (BSD-2) as the starting point, with the
  pure data-structure files as they are (idr, xarray, radix, scatterlist,
  seq_file, i2c-bitbang, hdmi), and a backend written for Rainyday (slab,
  page, work, kthread, timers, locks, RCU, PCI, firmware, sysfs).

## Steps, smallest first

Each step ends in a test in the regression suite.

0. **Owner's decisions:** the licence question above, and whether amdgpu
   on the Pavilion is the real-hardware goal. An Intel machine for i915
   would also be worth having.
1. **Kernel pieces, no DRM yet,** each useful on its own:
   - PAT with write-combining, and `/dev/fb0` mapped WC (faster right
     away).
   - Kernel threads: tasks with no user part that can sleep, giving up
     the big lock.
   - Callback timers, a sleeping `msleep`, `jiffies` and `ktime`.
   - Wait queues and completions on top of those.
   - Netlink hotplug uevents (mdev can use them too).

   Tests: in-kernel self-tests (`selftest.probe`-style).
2. **A LinuxKPI subset on those pieces:** slab, page, scatterlist, idr and
   xarray, work, kthread, timer, wait, mutex and ww_mutex, RCU, PCI, IRQ,
   firmware. Test: a small kernel unit that exercises them.
3. **The first proof: DRM core + GEM shmem + bochs, in QEMU (`-vga std`).**
   - `/dev/dri/card0` appears, and libdrm's `modetest` lists the
     connector and its modes.
   - A mode set (say 1024×768, then 1280×800) is checked by QMP
     `screendump`.
   - `/dev/fb0` follows the mode (fbdev-shmem), the console moves over
     from the boot framebuffer, and `nomodeset` keeps today's path.

   This takes in the DRM core, dma-buf and fences, the GPL files, the
   mmap path and the handover, but none of TTM, firmware, IRQs or a
   scheduler.
4. **X and Wayland on bochs:** Xorg's modesetting driver and a Wayland
   compositor (Weston with the pixman renderer), with libudev and seatd.
   Test: a screendump showing the desktop.
5. **virtio-gpu in QEMU.** This needs the Linux virtio bus over
   Rainyday's `dev/virtio.c`. With virgl, Mesa's 3D runs in QEMU, so step
   3's "3D" can be tested before real hardware.
6. **amdgpu on the Pavilion:**
   - TTM, drm_sched, the 12 Bonaire firmware files, the ATOM BIOS (VFCT),
     DC display, MSI.
   - First modesetting only (amdgpu's display alone). Then GL through
     radeonsi, then Vulkan through RADV.
   - Test: fordprefect's `rainyday.run` hook, with a report back.
7. **i915** (an Intel machine), then **nouveau**, then **xe**. Each is a
   new driver on the same layer.

Each step stands on its own. Steps 1 and 2 are kernel work in Rainyday's
style. Step 3 is the first DRM code.

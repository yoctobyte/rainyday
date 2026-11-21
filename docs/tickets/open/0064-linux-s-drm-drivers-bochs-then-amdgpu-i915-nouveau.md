---
id: 0064
type: feature
area: dev
prio: 40
parent: 
blocked-by:
owner:
created: 2026-11-21
summary: GPU support as the owner ordered it (display control first, then /dev/dri for X/Wayland/Mesa, then 3D), with Linux's DRM drivers unmodified on a LinuxKPI-style layer in the kernel. The inventory is docs/gpu.md; first proof: bochs in QEMU.
---

# 0064 Linux's DRM drivers (bochs, then amdgpu, i915, nouveau) through a LinuxKPI-style layer: display control, /dev/dri, Mesa

The owner's direction (2026-11-21, through the pixx session): display
control first (set and change the mode, follow the monitor, hotplug, two
screens; the boot framebuffer stays as the fallback); then `/dev/dri/card0`
with `/dev/fb0` following the mode; then 3D through Alpine's Mesa. Approach:
don't reinvent. Linux's DRM drivers unmodified, through a LinuxKPI-style
layer as FreeBSD's drm-kmod does, in the kernel (`docs/design.md`).

**The inventory, sizes, licences, interfaces against Rainyday, user-space
ABI, the Pavilion's GPU and the steps: `docs/gpu.md`.** The sources looked
at are on plexus in `~/gpu-ref` (drm-kmod, FreeBSD's linuxkpi, a sparse
Linux 6.14), not in this tree.

Blocked on the owner for step 0: a kernel with DRM is GPL-2 (dma-fence,
dma-buf, sync_file, the GEM shmem helper, drm_managed, drm_sysfs and bochs
are GPL-only), so choose between a GPL build option, modules, or MIT
rewrites.

Children to open when the work starts: the kernel pieces (PAT/WC, kernel
threads, timers, wait queues, hotplug uevents), the LinuxKPI subset, and
bochs.

Done when: on the Pavilion (`1002:665F`, Bonaire), amdgpu sets the
monitor's mode and follows a hotplug, X or Wayland runs on `/dev/dri/card0`,
and Mesa's radeonsi draws a GL test; with bochs and virtio-gpu tests for
each step in the regression suite.

## Log

- 2026-11-21: opened.

# drivers/gpu: Linux's DRM drivers as Rainyday processes

Ticket 0064, docs/gpu.md (plan A: FreeBSD's LinuxKPI with a user backend).

Two sides, as rump's:

- **kernel side**: drm-kmod's DRM core (Linux 6.14, as FreeBSD carries it),
  the drivers, FreeBSD's LinuxKPI headers, and FreeBSD's own kernel
  headers, all unchanged. Built freestanding (`-nostdinc`, no libc
  headers), as a FreeBSD module would be (`_KERNEL`, `KLD_MODULE`:
  locks and critical sections are calls, not inlines).
- **host side** (to come): the FreeBSD kernel functions and LinuxKPI's
  that the kernel side calls, in glibc C: pthreads, timerfd, memfds, the
  device gate (VFIO), and /dev/dri-host for the DRM device.

Files:

- `probe.sh FILE.c`: one file compiled on the kernel side (syntax only;
  `COMPILE="-c ..."` for an object), the include order as drm-kmod's
  drm/Makefile. It makes machine/ and x86/ (amd64's and x86's headers) and
  the headers FreeBSD's build generates (device_if.h, bus_if.h, pci_if.h,
  vnode_if.h) under `$TMPDIR/rainyday-gpu-arch`.
- `kconfig`: the CONFIG_ options (-DCONFIG_X).
- `linux-headers`: headers Linux has and drm-kmod lacks (the GEM shmem
  helper's), taken from Linux's tree.

The trees (`~/gpu-ref`, or FREEBSD=, LKPI=, DRMKMOD=, LINUX=):
freebsd-src (sparse: sys/compat/linuxkpi, sys/sys, sys/vm, sys/kern,
sys/amd64/include, sys/x86/include, sys/dev/pci, sys/net*, sys/bsm,
sys/security, sys/contrib/ck, sys/tools, ...), drm-kmod, linux-6.14.

State (2026-11-22): all 64 of drm-kmod's DRM core files compile (but
FreeBSD's console glue, linux_fb.c and vt_drmfb.c, not wanted). They
leave 307 symbols undefined, the host side's list: about 150 FreeBSD
kernel functions (mtx, sx, rw, callout, taskqueue, sysctl, newbus,
malloc, the file layer), 80 of LinuxKPI's own, 33 dma-fence and dma-buf
(drm-kmod's linuxkpi/gplv2), the rest libc and other DRM files. bochs
(Linux's) needs a small patch (pci_dev->resource, devm regions); the GEM
shmem helper is to be our own, on memfds (mapped into clients through
/dev/dri-host).

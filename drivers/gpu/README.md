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

Built so far (`make`: build/kernel.a, build/host.a, and build/undefined,
what the kernel side still lacks):

- the DRM core (drm-kmod's drm/, 72 files), LinuxKPI's own .c files (37,
  all of them but its console glue: linux_compat, linux_pci too), the
  dma-buf module (7), and FreeBSD kernel sources (taskqueue, sbuf,
  ck_epoch, kobj, newbus (subr_bus.c), eventhandler, sysctl, firmware,
  printf, uio, rman, pctrie, sglist, hints, scanf, and the generated
  kobj interfaces), all unchanged. LinuxKPI's sources are built without
  LINUXKPI_VERSION, as FreeBSD's base kernel builds them; drivers with it.
- `kern/`: FreeBSD's primitives in a process, ours: threads (a struct
  thread per host thread, curthread thread-local, one pcpu), locks (mtx,
  sx, rw, rm, condvars: FreeBSD's word encoding, futex waits), sleep
  queues and sleep/wakeup, the clock and callouts (one thread), malloc and
  uma, the VM (the direct map is the process's address space at 0; pages
  by address; device memory through the host's hc_mapdev), the SYSINIT
  start (bsd_init), copyin/copyout through a per-thread hook (the
  client's memory, via the bridge).
- `host/`: the hypercalls (hc.h), in glibc C.
- Symbols that would meet glibc's are renamed in kernel.a (redefine.syms:
  malloc, free, printf, ... to bsd_*); mem*/str* are libc's.

State (2026-11-22): `make boot` links the kernel side whole into a
process (build/boot) and starts it: 95 SYSINITs (locks, clock, LinuxKPI,
the DRM core's module load: its 256 minors registered with our devfs),
no complaints, exit 0. Nothing in it is %gs-relative (fbsd/machine's
pcpu.h, pcpu_aux.h and atomic.h: amd64's, those parts in C; objdump
finds none). Also compiled unchanged now: FreeBSD's pci.c, vga_pci.c,
pcib_support.c, iicbus, iicbb, iiconf, backlight.

`make ktest` (test/ktest.c): the primitives under load, 31 checks:
FreeBSD's mtx (sleep, spin, recursive), sx and rw (8 threads, readers
checking writers stay out), condvars, sleep/wakeup and their timeouts,
callouts (fire, stop, reset, drain, their lock held), taskqueues;
LinuxKPI's mutex, spinlock, wait queues, completions, kthreads
(kthread_stop's value), workqueues and delayed work, timers, jiffies.
Clean in 20 runs on all CPUs and 10 on one (taskset -c 0); with
BSD_LOCK_SLICE_MS=30000 (a lost lock wakeup would stall 30 s) the same
3.2 s. It found: sx and rw count sharers from bit 5, not 4; a struct
thread must be 32-byte aligned (lock words keep flags in the owner's low
5 bits: malloc's 16 made an owner look like another); _rw_wowned,
rw upgrade/downgrade, rm_init, mtx pools were missing.

Next: a host bridge (pcib) driver on VFIO under FreeBSD's pci (config
space from VFIO's config region, BARs registered for hc_mapdev,
interrupts by eventfd), bochs (Linux's, patched), our GEM shmem helper on
memfds, and the bridge to /dev/dri-host (kern/file.c's bsd_dev_* entry:
open, ioctl, read, poll, close; copyin/copyout to the client's memory).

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
sys/security, sys/contrib/ck, sys/tools, sys/dev/{iicbus,backlight,fb,vt,
iommu}, sys/teken, sys/ddb, ...), drm-kmod, linux-6.14.

bochs (Linux's) needs a small patch (pci_dev->resource, devm regions); the
GEM shmem helper is to be our own, on memfds (mapped into clients through
/dev/dri-host).

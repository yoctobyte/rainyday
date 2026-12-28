# Userland drivers: a monolithic kernel with its drivers outside

Rainyday is a monolithic kernel for programs and a microkernel for drivers.
Since this is the reverse of what a microkernel does, it is worth being
clear about what it is and why.

## The idea

A **microkernel** (MINIX 3, QNX, seL4 systems, Fuchsia's Zircon) moves
almost everything out of the kernel: filesystems, the network stack,
process management, drivers. A program's `read()` becomes messages
between servers. That gives isolation, at the price of IPC on every
ordinary system call, and a system whose programs are written for it.

A **monolithic kernel** (Linux, the BSDs) keeps all of it in kernel
space. System calls are cheap and direct, and every driver runs with the
kernel's full power: a bug in a sound driver can bring down the machine
or open it to an attacker.

**Rainyday splits along a different line:**

| | Where | Why |
|---|---|---|
| Processes, memory, scheduler, VFS, filesystems, pipes, sockets, TCP/IP, the system calls | kernel (monolithic) | programs' hot paths: one system call, no IPC; the Linux ABI as it is |
| What it takes to boot and to reach the machine: the root disk's driver, the console, interrupts, timers, the IOMMU, the device gate | kernel | needed before any process runs, or what keeps the drivers in their place |
| Everything else: USB, input devices, GPUs, sound, Wi-Fi, extra NICs and disks, and whatever is reused from NetBSD, FreeBSD or Linux | **processes** | the code with the most bugs and the least review, kept away from the kernel |

A program sees a monolithic Unix (Linux) kernel. The hardware sees, for
most of its devices, a microkernel's arrangement.

## How a driver process works

```
            hardware                       the rest of the system
   ┌──────────────────────┐          ┌──────────────────────────────┐
   │ registers  DMA  IRQs │          │ programs: read /dev/input/…, │
   └──────┬───────▲───┬───┘          │ a network interface, a disk  │
          │       │   │              └──────────────▲───────────────┘
   device gate (VFIO)                               │ Linux's own interfaces:
   BARs mapped, DMA memory,                         │ uinput, tun/tap, NBD/FUSE,
   interrupts as eventfds                           │ CUSE / ALSA
          │       │   │                             │
   ┌──────▼───────┴───▼─────────────────────────────┴───┐
   │ driver process (its own uid, mount namespace,      │
   │ seccomp filter): e.g. NetBSD's USB stack via rump   │
   └────────────────────────────────────────────────────┘
```

1. **Into the hardware: the device gate.** The kernel hands one PCI
   device to one process through Linux's VFIO interface
   (`/dev/vfio/…`): its BARs mapped into the process, its configuration
   space read and written through the kernel, its interrupts delivered as
   eventfds, and memory the device may DMA into. A device given to the
   gate is never touched by a kernel driver. (Ticket 0008.) Devices go to
   the gate at boot (`vfio-pci.ids=`), or later, one no kernel driver
   took, the way Linux binds vfio-pci: its `driver_override` set to
   `vfio-pci`, then its slot written to `/sys/bus/pci/drivers_probe` (or
   to `drivers/vfio-pci/bind`). A device a kernel driver holds is
   refused (EBUSY), as on Linux. A bridge is refused too: its windows
   and its bus reset reach devices that are not its owner's.
   The configuration space the owner sees is the device's, but for what
   is the kernel's (ticket 0035): the BARs and ROM are virtual (the device
   stays where it is), MSI and MSI-X are set by `VFIO_DEVICE_SET_IRQS`,
   the command register's INTx disable is virtual (the kernel masks the
   line; a device left asserting a shared line would storm it), the power
   state is virtual (the device stays in D0: from D3hot it may come back
   reset, its BARs at 0), and an FLR asked for in Device Control or
   Advanced Features is the kernel's reset, which puts the BARs back, as
   `VFIO_DEVICE_RESET` does. Pages mapped for the device's DMA are pinned:
   a write or a fork never leaves the device a page the driver no longer
   has (the child gets a copy of its own; ticket 0056).
2. **Back into the system: interfaces Linux already has.** A driver does
   not invent a protocol. Keys and pointer motion go through `uinput` and
   appear as `/dev/input/eventN`; packets through `tun`/`tap`; blocks
   through NBD or FUSE; sound through CUSE or an ALSA plugin. Every
   program that already works with those (a desktop, `ip`, `mount`) works
   unchanged. Where Linux's interface is a kernel one with no user-space
   counterpart, programs still see Linux's and only the driver's side is
   Rainyday's: `/dev/dri/cardN` (DRM) is served through `/dev/dri-host`,
   and `/dev/bus/usb` (usbfs, for libusb) through `/dev/usb-host`. The
   kernel copies the clients' data; a driver reaches a client's memory
   only during that client's own call.
3. **Walls around it.** Each driver runs as its own user (per class to
   start: `drv-usb`, `drv-net`), able to open only its device's gate and
   the interface it feeds, in its own mount namespace, under seccomp. A
   crash is a process exiting; the gate resets the device and it can be
   restarted. Concretely (`drivers/lib/confine.c`, ticket 0037), once a
   driver holds its device and the handles it will need, it gives up
   root in this order: a mount namespace of its own with an empty,
   read-only root (nothing to open: `/etc`, `/dev/vfio`, other groups
   are not there); the user's ids, no supplementary groups; no new
   privileges; a seccomp filter of the calls it makes, listed in each
   driver's header (anything else is EPERM: no `open`, `kill`, `ptrace`,
   `mremap`, `execve`, `socket`). Instances of one driver share the
   class's user; the filter lets `tgkill` reach only the driver's own
   threads, so they cannot signal one another. `tools/vfiotest.sh LIB=1`
   runs `drivers/lib/confine_test.c`: a confined driver holding a gated
   device fails to open a file, signal a sibling, `mremap` its BAR or
   `ptrace`. A rump kernel's threads, started before the driver
   confines itself, keep the old root (a root is per thread once a
   namespace is unshared, as on Linux); the filter, on every thread, is
   their wall.

**Devices of the chip itself** (no PCI: a Raspberry Pi's USB controller)
come through a smaller gate, `kernel/dev/vfio_platform.c`:
`/dev/vfio/platform-N`, with Linux's calls for registers and the
interrupt but no groups or containers (`include/uapi/rainyday/vfio_platform.h`).
These CPUs' caches do not see a device's DMA, so its memory comes from the
gate too: 2 MiB for each device, uncached, zeroed for every new owner. No
IOMMU stands before such a device: root's node, `CAP_SYS_RAWIO` to open it,
the device reset when its driver goes. `drivers/lib/vfiodev.c` hides the
difference; `drivers/lib/dwc2.c` is the first driver on it.

## The IOMMU, and honesty about trust

A device that can DMA can write anywhere in memory unless an IOMMU stops
it. So:

| | Who may run a driver | What the walls give |
|---|---|---|
| IOMMU and interrupt remapping (VT-d, ticket 0010; ARM: SMMUv3 and a GICv3's ITS, 0167) | any driver user | the device reaches only its own process's buffers, and raises only its own interrupts: a forged MSI is refused. Remapping is on when every unit has it and the DMAR names every I/O APIC (ticket 0033) |
| IOMMU, no interrupt remapping | trusted driver users (`CAP_SYS_RAWIO`), as Linux's `allow_unsafe_interrupts=0` | the device's DMA is confined, its interrupts are not: it can raise any vector, the kernel's included |
| No IOMMU (the default) | only trusted driver users (CAP_SYS_RAWIO), and it is logged | crash isolation and least privilege for the code, but not for the device's DMA: as trusted as an in-kernel driver |
| No IOMMU, strict (`vfio.enable_unsafe_noiommu_mode=0`) | none that use DMA | no userland drivers |

Some trust is inherent, IOMMU or not: a keyboard driver can type
anything, a disk driver sees the disk.

`CAP_SYS_RAWIO` is checked when the group (`/dev/vfio/N`) is opened, as
Linux checks it, and not again: a trusted driver that opened its group as
root keeps it after it gives up root and the capability. That is the
point (the device is opened, then the walls go up), and it means a
driver started trusted stays trusted for that device: confining it is
about the code, not about what the device may reach.

The IOMMU tells devices apart only as finely as the bus lets it, so the
gate works in Linux's isolation groups (ticket 0036;
`/sys/kernel/iommu_groups/N/devices`, each PCI function's `iommu_group`,
`/dev/vfio/N` named by group): everything behind a conventional PCI or a
PCIe-to-PCI bridge (which puts its own requester ID on their DMA) is one
group; so is everything below a port without ACS on the way to the root
(peer-to-peer requests that never reach the IOMMU), and the functions of
a multifunction device without ACS. The kernel turns ACS on where a port
offers it. A gated device that is not alone in its group (with a bridge,
a kernel-driven device, another gated one) is treated as if there were
no IOMMU: trusted driver users only. Linux's per-chipset quirks (ACS
that some chipsets have without saying so, DMA aliases of some
controllers) are not modelled: without them groups only come out bigger.

## Why it is worth doing

- **Reuse without importing risk.** The big driver collections (NetBSD's
  rump kernels, FreeBSD's drivers, eventually Linux's through a shim) can
  run as they are, in a process, rather than being merged into the
  kernel. Licences stay separate too: a GPL driver in its own process is
  a separate program (`PROVENANCE.md`).
- **Small kernel, same ABI.** The kernel stays small enough to read and
  to port to a microcontroller (`docs/design.md`), and nothing changes
  for programs.
- **Same code on Linux.** The gate is Linux's VFIO and the way back is
  Linux's uinput/tun/NBD, so a Rainyday driver process can be developed and
  tested on Linux (with `vfio-pci`) first, and the other way round.
- **Faults are survivable.** A driver that crashes takes its device with
  it, not the machine.

## What it costs

- **Latency on the driver's path:** an interrupt becomes an eventfd and a
  process wakeup; a key or a packet crosses into the kernel once more
  (uinput, tun). Fine for input, USB, sound and most NICs; not for the
  root disk (in the kernel) or a 100 GbE card (where DPDK-style
  polling in the process is the answer anyway).
- **Booting:** a driver process needs a running system, so whatever the
  boot needs stays in the kernel.
- **Without an IOMMU** the isolation is partial (above).

## Standing on NetBSD's shoulders

Drivers in user space are an old wish of system designers: the safety of
a microkernel without giving up a monolithic kernel's speed for everything
else. What usually stops it is not the idea but the drivers: every
operating system that wants them has to write them again, for every card.

Rainyday did not. Its network card drivers in userland are **NetBSD's**,
unmodified, running in an ordinary process through NetBSD's **rump
kernels**. Antti Kantee designed the "anykernel" architecture in the
NetBSD Project (his doctoral work, *Flexible Operating System
Internals: The Design and Implementation of the Anykernel and Rump
Kernels*, 2012) so that NetBSD's kernel drivers, network stack and file
systems can run on top of a small host interface, `rumpuser`, in a
process, a hypervisor or on bare metal. The NetBSD developers have kept
it working in the main tree ever since, and the drivers themselves are
the work of many people over decades (`if_wm.c`, the Intel driver, carries
the copyrights of Wasabi Systems and of Intel).

So the hard part, drivers that work on real hardware and a kernel
environment to run them in, was done long ago by others. What Rainyday added
is small: the device gate in its own kernel, and in `drivers/rumpnic` and
`drivers/lib/rumphost.c` a host side of about 630 lines that hands rump
the card's registers, interrupts and DMA memory through that gate and
connects the result to a TAP interface. All credit for making it possible goes to NetBSD and to
rump kernels' author; their notices travel with every binary
(`NOTICE`, `drivers/rumpnic/NOTICE.netbsd`).

The same route now carries NetBSD's USB stack (`drivers/rumpusb`: its
xHCI, EHCI, OHCI and UHCI drivers and hubs, serving libusb programs;
ticket 0080, background in `docs/rump-usb.md`) and stays open for sound
and other cards. pxx compiles NetBSD's rump sources too
(`docs/rump-pxx/`, ticket 0050), so rumpnic can be built by the same
compiler as the rest of Rainyday.

## And on FreeBSD's and Linux's

Graphics takes the same approach with a bigger driver collection.
`drivers/gpu` runs Linux's DRM drivers unchanged in a process, through
FreeBSD's **LinuxKPI** and **drm-kmod**, the layer and the port the
FreeBSD developers keep so that Linux's i915, amdgpu and radeon run on
FreeBSD; Linux's own bochs, virtio-gpu and nouveau go on the same layer.
What Rainyday wrote is the backend under LinuxKPI (threads, locks,
timers, memory and DMA over the gate) and the bridge to `/dev/dri`
(`docs/gpu.md`). The drivers are GPL-2.0: they stay separate programs,
never in the kernel (`PROVENANCE.md`).

## Prior art

- Linux's **VFIO** and **UIO**, used by DPDK and SPDK for fast NICs and
  NVMe. Rainyday takes its ABI from here: the same interface, used for
  ordinary drivers rather than special cases.
- **MINIX 3**, **QNX**, **Fuchsia**: drivers as processes, inside a
  microkernel.
- **NetBSD rump kernels** and GNU Hurd's `rumpdisk`: whole NetBSD driver
  stacks in a process.
- **L4's DDE** (Device Driver Environment): Linux drivers in user space
  on L4.
- **FreeBSD's LinuxKPI and drm-kmod**: Linux's DRM drivers on another
  kernel, in its kernel.

The combination, a monolithic Linux-ABI kernel that runs its
non-essential drivers as ordinary Linux-API processes, is what Rainyday
tries out.

## Status

- `uinput` and evdev: done (ticket 0007).
- The device gate, without an IOMMU: done (0008).
- VT-d: done (0010); with it a gated device reaches only what its owner mapped,
  and sends only the interrupts it was given (interrupt remapping).
- First driver: USB keyboards, mice and tablets (`drivers/usbhid`, our
  own small xHCI/EHCI/OHCI/UHCI + HID, and USB storage; 0011). Killed and restarted while the system runs,
  and confined by VT-d when there is one. In the live image and installed
  systems init starts it (and restarts it), the kernel keeps every xHCI, EHCI,
  OHCI and UHCI for it (`vfio-pci.ids=` by class), and once it holds the controller it
  runs as its own user `drv-usb`, with no new privileges, under a seccomp
  filter of about 30 system calls.
- USB network adapters of the CDC-ECM kind (`drivers/usbhid/ether.c`,
  0013 step 4): usbhid makes each one an Ethernet interface (a TAP that
  its helper nbdkeeper makes, with the adapter's MAC; the link as the
  adapter reports it, TUNSETCARRIER), on xHCI so far (a bulk-IN endpoint
  kept read: `usbdev_bulk_in_stream`). A device with several
  configurations gets its first one that is neither vendor-specific nor
  RNDIS, as Linux chooses, so RTL8153 adapters, whose second one is ECM,
  should work too. Checked by tools/usbnettest.sh (QEMU's usb-net).
- `/dev/net/tun` (TUN and TAP, Linux's TUNSETIFF; 0013): a process makes
  an interface beside the kernel's own (several Ethernet interfaces since
  0013 too), reads what the stack sends out of it and writes what it
  receives. That is the way out for a network driver process. Checked
  by tools/tuntest.sh.
- Network cards through NetBSD's drivers (`drivers/rumpnic`, a rump
  kernel over the gate, bridged to a TAP; 0013, docs/rump-nic.md): wm,
  pcn, re and vioif checked in QEMU (rge and igc linked in, untested). In
  the live image, every network card no kernel driver took goes to the
  gate at boot (rainyday-gate-nics), init runs rumpnic for it as the user
  `drv-net` under seccomp, and its interface (eth1, ...) gets DHCP.
- NetBSD's USB stack as a process (`drivers/rumpusb`, 0080): every USB
  device to programs through libusb, by a libusb backend of ours or by
  Linux's own libusb over the kernel's usbfs; isochronous high-bandwidth
  streaming checked on an Intel NUC with an SDR receiver (its exact rate,
  nothing lost). Not yet in the live image. Follow-ups (per-transfer
  cost, reset, cancelling one transfer): 0082.
- Display drivers (`drivers/gpu`, 0064, 0065; docs/gpu.md): Linux's DRM
  drivers as processes, `/dev/dri/card0` and `renderD128` served through
  `/dev/dri-host`; bochs and virtio-gpu in QEMU, radeon on an AMD
  Bonaire card, i915 on an Intel NUC (HD 6000). In the live image rainyday-gpud
  gates each display controller and starts the matching driver, which
  runs as the user `drv-gpu` (no seccomp filter yet); the console falls
  back to the firmware's framebuffer when no driver serves the card. The
  gate gives display devices a write-combining VRAM alias, the legacy VGA
  ports and Intel's OpRegion, and maps the firmware's reserved ranges
  (RMRRs, Intel's stolen memory) for them under VT-d.
- Sleep with drivers in processes (0067): a driver tells the gate it
  handles suspend; it is asked to quiet its device first, and a suspend
  whose driver does not answer is called off, never forced.

---
id: 0011
type: feature
area: gate
prio: 50
parent:
blocked-by:
owner: 
created: 2026-11-14
summary: The first userland driver: USB keyboards, mice and storage as a process (drivers/usbhid).
---

# 0011 First userland driver: USB keyboard and mouse (and storage)

State: done, with our own small xHCI + HID driver (`drivers/usbhid`);
rump stays the way to the rest of USB (below)

A USB stack as a process (source per 0009), running as its own driver
user over the device gate, driving QEMU's (and VirtualBox's) xHCI,
feeding keyboards and mice into `uinput`. The first real use of the
whole design, and the first piece real hardware needs.

Done when: in QEMU with `-device qemu-xhci -device usb-kbd -device
usb-tablet`, key presses and pointer motion reach `/dev/input`; killing
the driver process leaves the kernel running and restarting it works.

Plan per `docs/rump-usb.md`: first a trial on Linux (Alpine in QEMU,
gcc, Linux VFIO, `qemu-xhci`): NetBSD's usb/xhci plus a small rump
component for uhidev/ukbd/ums (none exists in the current tree), events
bridged to uinput. Then the same with pxx (gaps to pxx), then on
Rainyday's gate. Fallback if rump's build defeats us: our own small xHCI +
HID driver, possibly starting from coreboot libpayload's (BSD).

## What was done

Both ran side by side on 2026-11-14:

- **The rump trial, as far as it goes without hardware.** NetBSD-current's
  rump kernel with usb, xhci and a new HID component
  (uhidev/ukbd/ums/uhid, 62 lines of glue) builds with gcc as static
  Linux userland libraries in about 6 minutes. `rump_init()` boots, and
  `xhci_pci` attaches to a stubbed PCI bus. What's left is the real PCI
  hypercalls over vfiodev (estimated at 400-600 lines), five small
  upstream bit-rot fixes, and pxx. Built program: 2.2 MB stripped.
- **The fallback, which got there first: `drivers/usbhid`.** About 1,100
  lines:
  - `xhci.c`: controller, ports with hot-plug, control transfers and
    interrupt-IN endpoints, on `lib/vfiodev`.
  - `hid.c`: a report-descriptor parser for keys, buttons, X/Y relative
    or absolute, and the wheel; no boot protocol needed, so QEMU's
    usb-tablet works.
  - `usbhid.c`: one uinput device per HID interface (`lib/uinputdev`),
    named as the device names itself.
  - It uses only Linux's interfaces (VFIO, uinput), so it should run on
    Linux unchanged; that has not been tried yet.

Test: `tools/usbtest.sh KERNEL BUSYBOX`, with `IOMMU=1` and
`HOTPLUG=1` variants. It runs QEMU with qemu-xhci, usb-kbd and
usb-tablet, and drives them over QMP. inputtest finds "QEMU USB
Keyboard" and "QEMU USB Tablet" and sees A, motion and a click. The
driver is then SIGKILLed and restarted, and the check passes again.
SIGTERM removes the devices. All variants pass on the gcc kernel, with
and without VT-d.

Then (same day): in the live image and the installer, the kernel keeps
every xHCI for the gate (`vfio-pci.ids=` with a class, as Linux takes it),
init runs `usbhid -w -u drv-usb` and respawns it, and the driver becomes
`drv-usb` once it holds the controller (DMA memory and uinput handles
taken first; no new privileges; seccomp). Kernel-made nodes
(/dev/input/eventN) are now the kernel's, whoever's uinput made them.

On Linux too (2026-11-14): `tools/usbtest.sh` with
`LINUX=vmlinuz:modules` boots Alpine's linux-lts 6.18 (vfio-pci with
an IOMMU; Alpine builds no no-IOMMU mode) instead of Rainyday. The same
usbhid binary passes everything: hub, hotplug, uid 150 and seccomp, the
kill and restart. Linux insists on interrupt remapping before it gives a
device to type1 (QEMU: `intremap=on`, split irqchip); Rainyday has it now
too (ticket 0010), and usbhid passes under it (`IOMMU=ir`). The comparison found one difference in Rainyday's evdev,
now fixed: EVIOCGKEY/LED/SND/SW drop that type's queued events for the
reader, as Linux does.

USB storage (2026-11-15): the same program drives USB disks too (one
process owns a controller, so the class drivers live together).
`usbhid/storage.c` speaks Bulk-Only Transport and the SCSI commands every
stick answers: INQUIRY, TEST UNIT READY, REQUEST SENSE, READ CAPACITY 10
and 16, MODE SENSE for write protection, READ and WRITE 10 and 16, and
SYNCHRONIZE CACHE. It does reset recovery, and blocks of 512 to 4096 bytes
(an unaligned edge is read, changed and written back). Each disk becomes
`/dev/nbdN` (kernel/dev/nbd.c, Linux's interface). Making an nbd takes
CAP_SYS_ADMIN, so before giving up root the driver forks `nbdkeeper`
(drivers/lib). The keeper takes each disk's socket over SCM_RIGHTS (new
in the kernel) and sits in NBD_DO_IT; the confined driver only serves the
socket. Bulk endpoints are in the xHCI library (now drivers/lib/xhci.c).

`tools/usbstoragetest.sh` puts a usb-storage stick (MBR plus ext2) on
QEMU's xHCI. It mounts nbd0p1, reads a file, writes 1 MiB and reads it
back after a remount, then pulls the stick out (the disk and its
partition go) and stops the driver. It passes plain, as uid 150 under
seccomp, with VT-d and interrupt remapping, with 4096-byte blocks, and on
the pxx-built kernel. Card readers and removable media (same day): each
logical unit is a disk of its own. A unit with no medium waits, and
removable units are polled once a second. When a medium arrives, the unit
becomes a disk; when it is removed or changed, the disk goes (and comes
back for the new medium). CDs and DVDs (type 5, 2048-byte blocks) are
read-only. `CARD=1` tests this with a usb-bot "card reader": unit 0 a
disk, unit 1 an empty CD drive. A disc goes in over QMP and comes as a
read-only nbd1 with the right bytes; it is ejected and nbd1 goes. Passes
on Rainyday and on Linux. QEMU answers a TEST UNIT READY after the eject with
ILLEGAL REQUEST / LOGICAL UNIT NOT SUPPORTED rather than NOT READY, so
both count as the medium gone. Not yet: UAS (USB 3 sticks fall back to
their Bulk-Only setting 0), and storage in the pxx-built driver. pxx b034645b41 added socketpair,
sendmsg/recvmsg and the CMSG macros, so the driver builds, and its HID and
gate tests pass. But a pthread_create called from a second pxx object
hangs (repro s13 in docs/rump-pxx/repros, reported), so nbdkeeper's
NBD_DO_IT thread never starts.

On Linux too (2026-11-15): `tools/usbstoragetest.sh` with
`LINUX=vmlinuz:modules` (Alpine's linux-lts 6.18.63: vfio-pci, nbd and ext2
as modules, the xHCI given to vfio-pci, VT-d with interrupt remapping)
passes with the same usbhid binary as uid 150: the stick becomes
/dev/nbd0 through nbdkeeper, mounts, reads, writes, and goes when it is
pulled out. One difference, both behaviours correct: Linux drops
nbd0p1 only at the next open of the emptied nbd0 (it rescans lazily),
where Rainyday drops it at once.

Open:
- High-speed hubs are written but cannot be run here: QEMU (10.2) has only
  a full-speed usb-hub, and usb-host passes devices, not hubs. Reviewed
  against xHCI 1.2 section 6.2.2 and USB 2.0 sections 11.23.2.1 and
  11.24.2.7 (2026-11-14): the route string nibble per tier, the speed IDs,
  the Hub flag and port count, the translator (parent hub slot and port)
  set only for a full/low-speed device under a high-speed hub and
  inherited below it, the TT think time from wHubCharacteristics 6:5 on
  high-speed hub slots only, and the hub configured before its ports are
  powered. Multi-TT is not used (the MTT flag stays clear: one TT per hub,
  which is allowed, only slower). Needs a real high-speed hub on hardware.
  Full-speed hubs work: `HUB=1` puts the keyboard and tablet behind one.
  Hotplug on a hub port, and pulling out the hub with its devices, both
  work.
- Built with pxx (2026-11-14): `make -C drivers PXX=.../pascal26`
  (build-pxx/) gives a usbhid and a library test that pass everything the
  gcc builds do (hub, hotplug, uid 150 under seccomp, kill and restart,
  VT-d with interrupt remapping; `DRIVERS=build-pxx` for usbtest and
  vfiotest). Needs pxx >= 4225bfacc1: before it, its C library's mmap was
  a stub (no device mappings, flags dropped) and pread/pwrite were seeks.
  The system's interface headers are Rainyday's own (2026-11-15):
  include/uapi/linux/{vfio,uinput,seccomp,audit}.h, written from the ABI
  (numbers and layouts Linux's, checked equal to Linux's for all 123 values
  the drivers and kernel use), holding only what Rainyday implements; the rest
  is named in comments, so a program needing it fails when compiled. The
  drivers build against them with gcc and pxx (pxx takes nothing from the
  host), and the kernel's vfio.c and seccomp.c include the same headers, so
  kernel and drivers cannot disagree. The user/ tests stay on Linux's
  headers: they are run on Linux first, and so check the kernel against
  Linux itself. Not yet shared: uinput.c (its header needs <linux/input.h>,
  the kernel's evdev).
  Found on the way, in the kernel, both fixed: a device reset's 100 ms
  wait spun forever when the exiting process had a signal pending (the
  parent's kill), and kill() of an unreaped child said ESRCH.
- Mass storage: done in usbhid (BOT/SCSI, each unit a /dev/nbdN through
  nbdkeeper; see above).
- EHCI (USB 2.0) beside xHCI (2026-11-15): drivers/lib is split into
  usb.c (enumeration, hubs, the class drivers' interface usb.h) and one
  file per controller kind (xhci.c, ehci.c, behind usbhc.h). EHCI drives
  high-speed devices on its ports, and full/low-speed ones behind a
  high-speed hub by split transactions. That is what Intel chipsets with
  rate-matching hubs need; QEMU cannot emulate it, so that part is
  untested. A device that belongs to a companion controller is left to
  it. Interrupts: MSI-X, MSI or, new in vfiodev, the INTx pin
  (vfiodev_irq_done unmasks it). Checked in QEMU (usb-ehci) on Rainyday and
  Linux: keyboard and tablet with hotplug, storage, the card reader, VT-d
  with interrupt remapping, gcc and pxx builds (`HC=ehci` in usbtest and
  usbstoragetest).
- UHCI (USB 1.1, the companions of older Intel chipsets) (2026-11-15):
  lib/uhci.c, one TD per packet, a queue head per endpoint, the root ports
  polled. Its registers are in I/O space: vfiodev_io_bar, _io_read and
  _io_write (pread/pwrite on the region). BIOS legacy support (LEGSUP)
  is turned off. Checked in QEMU (piix3-usb-uhci, `HC=uhci`): keyboard and
  tablet with hotplug and behind a hub, storage, gcc and pxx, on Rainyday and
  Linux. (QEMU puts a hub on a UHCI's last port by itself when the
  devices fill it: usbtest's tablet is on that hub's port 1.)
- OHCI (USB 1.1 on AMD, VIA, NVIDIA and SiS chipsets, and their EHCI's
  companion) (2026-11-15): lib/ohci.c. Each endpoint's ED has its TDs in a
  ring after it; a transfer fills the ring from the empty TD at its tail
  and is done when the controller's head pointer reaches the new tail (the
  done queue is not used). The controller keeps the data toggles. A short
  packet before a bulk transfer's last TD halts the ED with a data
  underrun, which ends the transfer. A control or bulk ED leaves its list
  with the list stopped for a frame, since the controller keeps its
  current ED from one frame to the next. The firmware is asked to let go
  (OwnershipChangeRequest) when it holds the controller. Checked in QEMU
  (pci-ohci, `HC=ohci`): keyboard and tablet with hotplug and behind a
  hub, VT-d with interrupt remapping, storage, the card reader, 4096-byte
  blocks, gcc and pxx, on Rainyday and Linux.
- An EHCI with its companion (2026-11-15), as on Intel's ICH7 to ICH10:
  HC=companion in usbtest (ich9-usb-ehci1, ich9-usb-uhci1 on its ports
  1-2, two usbhid). The EHCI's usbhid gives the full speed keyboard and
  tablet to the UHCI's (PORTSC.PortOwner), which drives them, with
  hotplug and VT-d, gcc and pxx.
- The live image gates every xHCI, EHCI, OHCI and UHCI; init runs eight
  usbhid, each taking the first controller nobody holds.
- A controller that goes on after bus master is off (2026-11-15): QEMU's
  EHCI walks its schedules all the same, and when usbhid was killed it
  wrote into frames the kernel had already taken back (a GP in
  frames_alloc_contig). The kernel's vfio.c now stops any USB controller
  by its run bit before giving its pages back, and vfiodev_open leaves
  bus master off until the driver has reset the controller
  (vfiodev_bus_master).
- Sound and the rest of USB: through rump, with the spike as the starting
  point (`docs/rump-usb.md`).

## Log

- 2026-11-18: moved into the ticket folders (status was the State line above).

---
id: 0080
type: feature
area: dev
prio: 40
parent: 
blocked-by:
owner: kernel session (cddfdf8e)
created: 2026-12-05
summary: libusb-level access to any USB device through the userland xHCI driver, isochronous high-bandwidth IN, and a Rainyday vs Alpine streaming benchmark with the SDR "black" on the NUC. Owner: do not start before the go.
---

# 0080 Generic USB access from userland (usbfs for libusb), isochronous high-bandwidth IN, SDR streaming benchmark on the NUC

What and why.

Done when: 

## Log

- 2026-12-05: opened.

From the owner via poke-bc, 2026-12-05. NOT TO START until the owner gives the go (weighing
the cost; tokens limited).

Test device: SDR "black" on the NUC (fleet-notes HOSTS.md nuc row): MSi2500 clone, USB
1df7:2500, high-speed, xHCI 0000:00:14.0 port 2-2. Isochronous IN high-bandwidth,
wMaxPacketSize 0x1400 (3 x 1024 B per microframe, up to ~24 MB/s), plus a 1x1024 and a bulk
512 endpoint. Linux userland: libmirisdr-5 + SoapyMiri (fleet-notes PROJECTS.md, loopantenna).

Today: xHCI 9cb1 and EHCI 9ca6 go to the vfio userland drivers; only usbhid.N runs; no
/dev/bus/usb or usbfs, so the device is unreachable. Under Alpine (`nuc boot alpine`) it
enumerates with no kernel driver bound: the reference.

Possible cut: (1) generic device access from userland, usbfs-like, enough for libusb
(control, bulk, interrupt; claim/release); (2) isochronous, high-bandwidth (mult 3) IN; (3) a
benchmark streaming black at 2-8 MS/s for N minutes, gaps and CPU use, Rainyday vs Alpine,
same box.
- 2026-12-05: Owner decisions: both routes, B (usbfs in the kernel, unmodified libusb) as the compatible fallback, A (a libusb backend to the USB process, no kernel) as the speed path. The way forward: NetBSD's USB stack as a rump kernel (xhci, ehci, hubs, ugen; libusb's NetBSD backend), as rumpnic; our own drivers/lib/xhci.c + a usbd only if rump falls short (high-bandwidth isochronous, per-transfer cost). First step when the go comes: a short look at NetBSD xhci isochronous, its PCI/interrupt glue on our vfio, and per-transfer cost.
- 2026-12-05: Look at NetBSD rump USB (go from the owner): it fits. (1) Our tree's xhci.c (NetBSD 1.193, 2026-06) does isochronous; for high-speed it takes the extra transactions per microframe from wMaxPacketSize (UE_GET_TRANS: black's 0x1400 = 3 x 1024) as max burst, as the spec says. ehci too. (2) Rump has the components: sys/rump/dev/lib/libusb (usb, usbdi, uhub, roothub) and libpci_usbhc (xhci_pci, ehci_pci, ohci, uhci); both build cleanly in ~/rainyday-payload/rump-gcc with our gcc rump build (two dirs more in tools/rump-build.sh; tried with a separate CCLOG, rumpnic's log untouched). (3) The PCI glue is rumpnic's: config space, BAR map, one interrupt through vfio (an irq thread), DMA in single pieces up to 2 MiB from vfiodev; xhci needs nothing else that I saw. (4) Cost: NetBSD asks an interrupt per isochronous frame (BEI under #if 0) but sets xHCI interrupt moderation to 8000/s (4000 on LynxPoint), so at most ~8000 wakeups/s through vfio; enabling BEI except on the last frame is a small local patch if CPU use shows it. ugen is not in rump's libusb: route A serves clients from usbdi directly (usbd_open_pipe, usbd_setup_isoc_xfer), route B forwards usbfs to the same process. Next: a usbrump driver (rumpnic's shape: vfio xHCI, rump boot, attach, list devices) on the NUC; then black's descriptors, then isochronous streaming.
- 2026-12-05: open -> working. started: rumpusb
- 2026-12-05: Step 1 done: drivers/rumpusb (NetBSD's xhci/ehci/ohci/uhci, usb, uhub in a rump kernel; the host side split out of rumpnic as drivers/lib/rumphost.c, rumpnic re-tested: rumpnictest PASS). Two rump fixes: NUSB_DMA=1 for rump's libusb (rump builds without _KERNEL_OPT, so usb_dma.h was never read and the first transfer tripped usbdi.c's ub_usedma assertion; tools/rump-build.sh adds it), and a bus_dmatag_subregion stub (EOPNOTSUPP: EHCI goes on with the whole tag). tools/rumpusbtest.sh: QEMU's xHCI (USB 3 stick on the SS root hub, keyboard and tablet on the HS one), EHCI, and xHCI with an Intel IOMMU all enumerate ("not configured": no class drivers linked). Cosmetic: 'xHCI version 0.0' on QEMU's controller. Next: the NUC's 9cb1 with black.
- 2026-12-05: On the NUC (Rainyday 724ff8f from disk, usbhid stopped for this boot): rumpusb on /dev/vfio/3 attaches NetBSD's xhci to the Intel 8086:9cb1 (xHCI 1.0, MSI), SS and HS root hubs (4 and 11 ports), and finds black (1df7:2500, class 255/255, rev 2.00, uhub1 port 2), the HP keyboard and Intel Bluetooth 8087:0a2a. Next: black's interfaces and isochronous streaming.
- 2026-12-06: Step 2a: drivers/rumpusb/rdusb.c, a NetBSD driver in rumpusb's rump kernel (in libusb, registered by RUMP_COMPONENT: cfdriver/cfattach/cfdata by hand, usbdevif wildcards), takes every device nothing else does (generic match, as ugen) and lists its configurations, interfaces, alternate settings and endpoints (with the high-bandwidth multiplier). QEMU (rumpusbtest PASS): the keyboard and tablet (interrupt 81, 8 bytes) and the stick (USB 3.0, bulk 81/02, 1024) as rdusb0-2. With rumpusb -s N an MSi2500 streams for N seconds: Linux msi2500.c's register setup at 2.048 MS/s 8-bit, alt 1, 8 x 8-frame isochronous transfers in flight, a line a second (MB/s, packets, samples lost by the header's counter).
- 2026-12-06: Step 2 on the NUC (Rainyday, UEFI, usbhid stopped; rumpusb -s N /dev/vfio/3): black (MSi2500) streams through NetBSD's xhci in a userland process: 2.048 MS/s 8-bit (Linux msi2500.c's registers), alt 1, isochronous 81 3x1024, 8 x 8-frame transfers in flight: 4.20 MB/s (4,202,496 B/s = 4104 packets/s), 10 s and 60 s runs with 0 samples lost (the header's counter) and 0 errors, ~1000 transfers/s; whole machine 1.80% busy of 4 CPUs over 15 s of streaming. Also listed: the HP keyboard and Intel Bluetooth 8087:0a2a (its isochronous alt settings 9-49 bytes). Linux baseline (same rate) left to poke-bc. Next: route A (libusb over usbdi).
- 2026-12-06: Step 3, route A: libusb-1.0 over rumpusb. rumpusb serves its devices on /run/rumpusb.sock (-S, -m; drivers/lib/rpusb.h: LIST with descriptors, OPEN, configuration, interfaces, alternate settings, clear halt, and on a second, per-handle connection SUBMIT/COMPLETE/CANCEL for control, bulk, interrupt and isochronous transfers; rdusb.c does them with usbdi: pipes opened on first use, usbd_xfers kept per pipe, failures usbd_transfer refuses at once reported by hand since no callback runs). drivers/libusb/rainyday_usb.c is libusb 1.0.29's backend for it (build.sh: libusb's core plus it in place of linux_usbfs; .a, .so.0, listdevs, xusb). QEMU (rumpusbtest.sh with LIBUSB): listdevs lists keyboard, tablet, stick; xusb on the stick: strings, Max LUN, SCSI INQUIRY, READ CAPACITY, block 0 read back byte for byte: PASS. NUC: poke-bc's msibench (the Alpine baseline program, unchanged, static against this libusb): 10 s 4,161,023 B/s, 60 s 4,160,805 B/s: the theoretical 4,161,016 to 0.01%, 0 samples lost, 0 iso errors, 8.3% busy of 4 CPUs (Alpine's own libusb on Linux: 4,160,892 B/s, 2.8-3.1%). The +1% of step 2 was rdusb's own per-second count (kpause ticks in the rump kernel), not Rainyday's clock: CLOCK_MONOTONIC times the stream exactly. The extra CPU: every byte copied through the socket twice and two processes woken per transfer; shared memory for transfer buffers if it matters. Not done: reset, hotplug, cancelling one transfer alone (NetBSD aborts the endpoint). Next: route B (usbfs).
- 2026-12-06: Step 4, route B: Linux's usbfs in the kernel (kernel/dev/usbfs.c, unit CONFIG_USBFS, on in pc). rumpusb opens /dev/usb-host (CAP_SYS_ADMIN; -K: not) and tells of each device (ADD with its descriptors, REMOVE; rdusb's attach and detach say when), and does the kernel's requests (the rpusb messages, now include/uapi/rainyday/rpusb.h, the device in arg5). The kernel makes /dev/bus/usb/BBB/DDD (major 189, minors its own) and sysfs's devices/usb/BUS-PORT (busnum, devnum, speed, bConfigurationValue, descriptors, uevent; listed in bus/usb/devices, which now always exists: libusb's init failed without it) with uevents; bus numbers per controller, every host's together. Programs' data is copied by the kernel (OUT at SUBMITURB, IN at REAPURB): rumpusb never reaches a program's memory. Offered: CONTROL, BULK, SETINTERFACE, SETCONFIGURATION, CLAIM/RELEASE, SUBMITURB (iso, interrupt, control, bulk; 1 MiB a URB), DISCARDURB (its endpoint's queue), REAPURB(NDELAY), CLEAR_HALT, CONNECTINFO, GET_SPEED, CONNINFO_EX, GET_CAPABILITIES (zero packet, no packet size limit, reap after disconnect); GETDRIVER/IOCTL ENODATA; RESET EIO. /dev/usb-host moves one message a read or write (rw_user, as /dev/fuse). QEMU (rumpusbtest.sh with LINUXUSB: stock libusb 1.0.29's listdevs and xusb, built for Linux, unmodified): the three devices listed, xusb on the stick (strings, Max LUN, INQUIRY, READ CAPACITY, block 0 byte for byte): PASS on the gcc and pxx kernels, route A in the same run.
- 2026-12-06: Step 4 on the NUC (kernel 546a6bf installed, the old one as rainyday.elf.prev): rumpusb -S - (kernel link only) gives /dev/bus/usb/001..003 and sysfs 1-2, 1-3, 1-7 (black 1df7, the keyboard 0d62, Bluetooth 8087). poke-bc's msibench built static against stock libusb 1.0.29 (Linux backend, unmodified): 10 s 4,161,015 B/s, 60 s 4,160,814 B/s (theoretical 4,161,016), 0 samples lost, 0 iso errors, 11.0% busy of 4 CPUs. Compared: route A 8.3%, Alpine's Linux 2.8-3.1%. Both routes work end to end with black; the CPU gap is copies and wakeups (program -> kernel -> rumpusb and back; route A one copy less). Next, if wanted: shared buffers, BEI on isochronous frames (rdusb/xhci interrupt per transfer), reset, cancelling one transfer.
- 2026-12-06: Follow-ups (performance, shared buffers with their security rules, reset, single-transfer cancel, hotplug test) in 0082. The plan's three parts are done.
- 2026-12-06: working -> done. both routes and the black benchmark done; the rest in 0082

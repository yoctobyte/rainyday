---
id: 0082
type: feature
area: dev
prio: 20
parent: 
blocked-by:
owner:
created: 2026-12-06
summary: optional USB work after 0080, mostly per-transfer cost (CPU 8-11% vs Linux 3% streaming black), plus shared transfer buffers (with their security rules), reset, cancelling one transfer, streams.
---

# 0082 USB after 0080: per-transfer cost, shared buffers, reset, single-transfer cancel

0080 delivered both routes: libusb over rumpusb's socket (A) and Linux's
usbfs in the kernel (B). Black streams at the exact rate with 0 lost, but
the CPU cost is high. Over 4 CPUs, streaming 4.16 MB/s at 2.048 MS/s:
Alpine's Linux 2.8-3.1%, route A 8.3%, route B 11.0%.

Where the cost is (an estimate, not yet profiled): copies are cheap at
4 MB/s (well under 1% of a core). The cost is per transfer: about 1000
transfers a second, each an xHCI interrupt through vfio into rumpusb, a
softint, a completion queued to the server thread, a write to the
client (route B: the kernel, then the program's poll and REAPURB), and
the client's resubmit back down. So lower the number of wakeups first,
then the copies.

## Items, roughly in order of payoff

1. **Measure first.** Run perf or rdtsc counters on the NUC while black
   streams: interrupts a second, context switches a second, and time in
   rumpusb, the kernel and the client. That shows which of 2-4 matters.
2. **Fewer xHCI interrupts per isochronous transfer, without patching
   NetBSD.** The owner's rule (2026-12-06): don't patch borrowed driver
   code unless there's no way around it, and then as a clearly marked
   patch file applied by tools/rump-build.sh, never a silent edit.
   Packaging is undecided (Alpine for now, maybe Debian). Ways around
   it first:
   (a) The interrupter's moderation interval (IMOD), written from our
       own host glue in rumpusb after attach: rumpusb owns the BAR
       through vfio.
   (b) Fewer, larger transfers: more frames per transfer, a client's
       choice.
   (c) Coalescing on our side of the vfio interrupt.
   Only if all of these fall short: a marked patch to set BEI on all but
   the last TRB (NetBSD's xhci.c has it under #if 0).
3. **Batching.** The server sends every completion queued since the last
   wake in one go (route A: one writev; route B: one write of several
   COMPLETE messages to /dev/usb-host, which the kernel would then
   accept). The kernel wakes the program once per batch. Submissions
   get batched the same way (libusb submits 8 at start).
4. **Route B's extra hop.** program -> kernel -> rumpusb copies the data
   twice, and rumpusb's read/write wake two processes. The kernel could
   hand rumpusb the request without a separate read: an io_uring-like
   ring in a shared page, or one read returning many messages.
5. **Shared transfer buffers (zero-copy).** Worth it only at high rates
   (USB 3 storage or video, 40+ MB/s); see the security rules below.
6. **Reset** (USBDEVFS_RESET / libusb_reset_device). Today it returns an
   error. Use NetBSD's usbd_reset_device or a port reset plus re-enumerate;
   the device may come back with another address (REMOVE + ADD).
7. **Cancelling one transfer.** NetBSD aborts a whole pipe. Recent
   NetBSD has usbd_xfer_abort; check our tree's usbdi.c. Today
   DISCARDURB / libusb_cancel_transfer ends everything queued on the
   endpoint, which is fine for programs that stop all their transfers
   together but wrong for one that times out a single read.
8. **Streams** (USB 3 bulk streams, UAS): only if a device needs them.
9. **Hotplug tested for real.** ADD/REMOVE and uevents are written but
   untested on a replug; pair it with 0079's replug test.
10. **rdusb's own counter** counts ~1% fast (kpause ticks); either fix it
   or remove the -s test mode now that msibench exists.

## Shared buffers: security rules

A USB device is untrusted: anything can be plugged in. But it is not a
DMA master. The xHCI controller does all DMA, only into the buffers its
TRBs name, at most the TRB's length, and inside rumpusb's IOMMU domain. A
device controls only the bytes and lengths it sends. So sharing buffers
doesn't widen what a device can do; the risks are between the processes
and the kernel:

- **Opt-in, dedicated memory only.** As Linux's usbfs mmap
  (USBDEVFS_CAP_MMAP, libusb_dev_mem_alloc): the program asks for buffer
  memory on its fd. Never map a program's arbitrary pages into rumpusb.
  A rogue rumpusb then sees only USB data, which it sees anyway.
- **Metadata never in shared memory.** Lengths, iso packet lengths,
  status and endpoint go in copied messages and are checked against the
  buffer's size by whoever acts on them. Shared memory holds only data
  bytes, so a TOCTOU race only corrupts data the other side could forge
  anyway.
- **Pinned for the transfer's life.** Pages stay held (and IOMMU-mapped)
  until the transfer has completed or been aborted. A program that
  unmaps or exits mid-transfer must not free pages the controller still
  writes. The IOMMU unmap comes before the pages are freed.
- **Zeroed when handed out, per open file.** No data from an earlier
  user, and none between programs.
- **Without an IOMMU (noiommu gate)**, DMA is unconfined anyway; shared
  buffers add nothing new there.

The real exposure from a hostile device stays where it is today:
descriptor and protocol parsing in rumpusb (NetBSD's code, confined to its
process and IOMMU domain) and in the client (libusb, the program).
Shared buffers don't change that.

Compare the GPU (drihost): the card itself is a programmable DMA master,
so the IOMMU domain is the whole defence. For USB the controller is
known and the device is not; the device's power is the data alone.

Done when: items 1-3 measured and done, with CPU for black within about
1.5x Linux's; 6 and 7 working; 9 tested on the NUC.

## Log

- 2026-12-06: opened.
- 2026-12-07: Reset done (both routes): libusb_reset_device / USBDEVFS_RESET -> RPUSB_RESET -> rdusb_reset: usb_needs_reattach, NetBSD's event thread detaches, resets the port and attaches anew (usbd_new_device may only run there), rdusb's attach gives the device its old id, so the kernel's /dev/bus/usb node stays. Needed by the MSi2500: once stopped it streams nothing until a port reset (the NUC soak's 0 B/s after the first msibench; SET_CONFIGURATION does not help). rumpusbtest: drivers/libusb/usbreset (two resets, then the stick reads) on route A and B, xhci and ehci. drivers/libusb/build.sh STOCK=1: stock libusb's Linux backend for the route B programs.
- 2026-12-11: The NUC soak found rumpusb dying with SIGSEGV at start every ~31 s (no USB since 0096's vDSO): librumpuser's rumpuser_dl_bootstrap takes a static glibc program by a link map of one object; with a vDSO glibc lists two, and it walked the static program's missing dynamic section. rumpnic had the same crash. Fix around NetBSD's code: rumpnic and rumpusb link with -Wl,--wrap=dlopen, and lib/rumphost.c's __wrap_dlopen returns NULL (rump's own 'statically linked' exit). NUC, put in place on the running head image: USB back, black (msibench, route B) 4,161,116 B/s, 0 lost, 0 iso errors, CPU 7.83% of 4 (was 9.9-11.0% before the pipe, socket and tty poller changes in 0081; Alpine 3.05%).
- 2026-12-11: A kernel sampling profiler, to see where USB streaming's kernel time goes: kernel/kprof.c. Each CPU's timer tick that lands in kernel mode records the interrupted address (before the big lock is taken, so waiting for the lock shows); /proc/kprof (root, 0600) starts with 1 (cleared), stops with 0, reads one address a line; tools/kprof.sh ELF SAMPLES gives the top functions. user/kproftest (quick list): ok. Why: the NUC's black stream (msibench, route B, 4063 packets/s) is 8.5% busy, of that 90% system time (30 s: user 107, sys 915 ticks of 12000); by thread, rumpusb.1 user 93 sys 718 (its /dev/usb-host server thread most, then a second thread and the interrupt thread), msibench sys 83, rumpusb.2 17, usbhid-bus 10; interrupts ~4400/s. The kernel's own time is what to find.
- 2026-12-11: kprof reworked: a timer's samples cannot see the kernel at work, since the kernel runs with interrupts off except when idle (the NUC run: 11335 of 11371 samples in cpu_idle_wait). Now exact accounting instead: each syscall's own CPU time (its thread's accounted time from entry to return: lock waiting in, sleeping out) by process and syscall number, and each trap's and interrupt's handling time by vector (page faults, device interrupts; from idle under '-'). /proc/kprof's report: 'name tgid what count ns'; tools/kprof.sh REPORT [SECONDS] sorts and names it. kproftest: its read(2)s counted and timed, the report fixed once stopped, root only.
- 2026-12-11: Found on the way (a kprof report copied off the NUC came out garbled): sendfile from a file into a socket or pipe that took only part of a chunk lost the rest, because the file's offset had already moved past it; the copy came out short, or ended early with 0 (busybox cat through sshd's socket). On the NUC: 66536 of 70677 bytes through a slow-read socketpair. Fix: the file's offset goes back by what the output did not take. splicetest gets the case (a 70 KB file into a socketpair read slowly): FAIL before, ok after.
- 2026-12-11: First NUC profile (black, 30 s, 4063 packets/s; kernel time 27.5% of one CPU = 6.9% of four, matching the 7.85% busy): rumpusb.1 read 7000/s at 17.0 us (12% of a CPU), futex 12300/s at 6.7 us (8%), its interrupt thread's write 2000/s at 12.2 us, its poll 2000/s at 3.8 us; msibench poll 1000/s at 19 us, ioctl 3000/s at 1.6 us; the xHCI's MSI 4000/s at 1.1 us. So it is not the interrupt rate: rumpusb's own syscalls cost 6-17 us each, far above a syscall's 1-2 us. kprof now also reports each syscall's wait for the big lock at entry (lockN), to see whether that is lock contention among rumpusb's threads and msibench.
- 2026-12-11: Profile with lock waits (black, 30 s): rumpusb.1 read 18.1 us a call of which 2.0 us lock wait; futex 6.6 us of which 6.2 us lock wait (12300/s: the big lock, nothing else); its interrupt thread's write 11.5 us (7.9 lock wait); msibench poll 18.0 us (15.0 lock wait). The read's own 16 us: rw_user allocated its buffer for the most a /dev/usb-host message may be (RPUSB_HOST_MAX, 1 MiB + 64 KiB: 272 zeroed frames mapped, then unmapped with their TLB flushes) for every read, ~2000 a second, for messages of a header and a few hundred bytes. Fix: usbhost_next_len waits for the next message and gives its size; rw_user's buffer is that (another reader taking it first, and a bigger one next: tried again). rumpusbtest (xhci; routes A and B; usbhid -b): PASS.
- 2026-12-11: NUC after 1fca8ef and c151249 (black, 30 s): kernel time 15.4% of one CPU (was 27.5%); rumpusb's read 1.8 us a call (was 18.1). Of the 4.6 s left, ~3.4 s is waiting for the big lock at syscall entry: futex 5.4 of its 5.8 us, the interrupt thread's write 10.0 of 13.6, msibench's poll 18.6 of 21.4, ioctl 1.1 of 2.1; the work itself ~1.2 s. Next: who holds the lock that long (the holders' own time is small: likely the idle CPUs' scheduler or the wakeup path), by kprof of hold time per site.
- 2026-12-11: kprof now says who holds the big lock (d19dd3e) and who woke every poller (59569b9). NUC, black stream, 30 s, before: the lock held 19% of the time, 54% of that by the scheduler (5.1M pieces: resuming processes); every idle poller (acpid, udhcpc, sh, dropbear, usbhid-bus) resumed 8000 times a second. Cause: all pollers sleep on one channel, and an eventfd's change woke all of them: vfio's interrupt eventfd (msi_handle, 4000/s) and eventfd reads (4000/s). d685d1c: keyed poll wakeups: poll/select/epoll_wait record (a 64-bit filter) the eventfds they looked at; an eventfd's change wakes those and the sleepers that are not polling; all else still wakes all. After: kernel time 17.4% -> 11.7% of one CPU, the lock held 12.1%, futex 6.7 -> 0.9 us a call (its lock wait 6.2 -> 0.5). Left as wakers of all: usbhost_write, kurb_send, pipe_write, pipe_read (1000/s each). user/pollwaketest (quick list): each way of waiting on an eventfd still woken; a pipe's poller resumed 303 times by 600 eventfd changes before, 2 after.
- 2026-12-11: d97032b: pipes and /dev/usb-host keyed too (enqueue, a finished URB, a pipe's read and write wake only their pollers; a pipe's close, a device gone, a host closed still wake all). NUC, head d97032b, black stream, 30 s: kernel time 4.5% of one CPU (27.5% at the start of this ticket, 11.7% after d685d1c); the lock held 5.5% of the time; lock waits 0.4-0.6 us a call (futex was 6.2, poll 18.6, write 10.0); no hot waker of all pollers left (signal, exit, pipe close: ~1/s). The 0109 check (an 8 KiB-plus file over ssh) still byte-exact.
- 2026-12-11: Item 7 done: cancelling one transfer. DISCARDURB (route B) and libusb_cancel_transfer (route A) now send CANCEL with RPUSB_CANCEL_ONE and the transfer's tag. NetBSD cannot abort one transfer: xhci_abortx empties the endpoint's whole ring, and usbd_xfer_abort belongs to the pipe methods. So rdusb's rdx_abort aborts the pipe, then sends the other transfers of ours again at once, in their order, unseen by their clients; only the one asked for ends, as cancelled. Found on the way, and older: NetBSD's pipe abort (usbd_ar_pipe) calls back only for the transfer the controller had begun. Transfers still queued behind it (NOT_STARTED: xHCI's interrupt pipes start one at a time) were dropped without a word, so every whole-endpoint cancel and every close left the kernel's URBs and libusb's transfers waiting forever, and leaked their rdx. Now rdx_abort lists our transfers first and ends (or resends) any the abort passed over; close and device close use it too. Test: user/usbdiscardtest in tools/rumpusbtest.sh (route B). Three interrupt-IN URBs wait on QEMU's tablet and the middle one is discarded: it alone comes back -ENOENT, then the tablet moves (QMP) and the other two come back with reports, in order. PASS on xHCI and EHCI, with usbhid, route A and the resets in the same runs. The old rumpusb fails it: the first URB is cancelled, and the two behind it never come back. (QEMU's usb-kbd and usb-tablet share 0627:0001; the test tells them apart by the interface protocol.)
- 2026-12-11: NUC, head 917f387 (full mklive), msibench black 36 s: 4,160,759 B/s, 4063 packets/s, 0 lost, 0 iso errors; the whole machine 1.79% busy over 4 CPUs (Alpine's Linux on the same stick: 2.8-3.1%; route B was 11.0% at the start). The 'done when' bar (within 1.5x of Linux) is passed, below Linux even, without the batching (item 3) or a shared ring (4): the cost was the kernel's (the 1 MiB read buffer, every poller woken), not the hops. Left: item 9 (hotplug on a real replug), and 5, 8 and 10 as optional.
- 2026-12-11: Item 9 (hotplug) in QEMU: rumpusbtest's new hplug phase holds the stick's /dev/bus/usb node open while QMP takes the stick out (device_del): the node and its sysfs directory go, a read of the held node gives ENODEV (usbfs_read did not check that the device was gone: fixed), then a new stick goes in (blockdev-add, device_add): it enumerates, its device descriptor reads through its new node, and rumpusb stays up. xHCI and EHCI: PASS. (Not a SCSI read after the replug: the new stick's first commands meet a unit attention, and on that path QEMU 10.2's usb-storage asserts now and then, usb_packet_copy: QEMU's, seen 1 run in 8.) Also in rdusb: a zero-length OUT is sent with USBD_FORCE_SHORT_XFER and a zero-length IN completes at once with nothing (NetBSD's ehci asserted on both: seen once in the loop). Still open: a real replug on the NUC (needs someone at the box), items 5, 8 and 10.
- 2026-12-13: Item 10 done: rdusb's -s stream counter times each second by microuptime, not by kpause's ticks (which came out ~1% short), and prints the microseconds; the rates and the average from the clock. rumpusbtest PASS (xHCI); the stream itself needs the NUC's MSi2500. Left: a real replug (item 9, someone at the box), 5 and 8 optional.
- 2026-12-13: Bulk transfers over 64 KiB. NetBSD's xhci takes one TRB per transfer and asserts len <= 0x10000: a bigger bulk or interrupt URB from any usbfs client panicked rumpusb, and every device behind it went (our usbfs says CAP_NO_PACKET_SIZE_LIM, so libusb sends large ones as they come: HackRF's are 256 KiB). rdusb now sends such a transfer as 64 KiB pieces in turn from its completion (ended by a short piece; the zero-length packet on the last only; an abort's resend sends the piece under way again); the whole data in a buffer kept with the transfer (kmem_free is not allowed in the softint where transfers end). usbhid storage's commands now as Linux's usb-storage: 240 sectors (120 KiB), 2048 (1 MiB) on SuperSpeed, one URB per command; nbd's requests up to 1 MiB (one round trip to the server). usbfstest (SuperSpeed sticks: 1 MiB commands in 16 pieces) PASS, rumpusbtest xHCI and EHCI PASS, nbdtest (1 MiB writes and reads, unaligned) ok. Found on the way: with the 1 MiB commands before the pieces, usbfstest failed (rumpusb's panic); its guest now prints rumpusb's and usbhid's log tails.
  NUC (head image, the Cruzer Blade, USB 2): sequential reads 17.7/25.1 MB/s (before 18.3/24.3; Alpine 22.3/33.6), writes 7.4/7.8 (before 6.4/7.7; Alpine 9.8/9.9): command size is not the gap. 512-byte reads (one command each): ~820 us a command, Alpine (O_DIRECT) ~213 us: some 200 us more per USB transfer (each command is three: CBW, data, CSW). Next: where that goes (deep C-state exits on wakeups: /proc/sys/kernel/idle_deep_us; rumpusb's interrupt-to-completion path; usbfs's hop).
  Seen in one boot of the same image: rumpusb for the xHCI first found no controller in /dev/vfio, came up on its wrapper's retry 30 s later, and then nothing on the root ports past 2 (the stick, the ESP32-C3, Bluetooth) attached; the boot before was fine. A boot race to look at.
  Measured further (NUC, 5234c26): not C-states (idle_deep_us huge, or a core kept busy: the same 0.8 ms a 512-byte command, 25.2 MB/s). One control transfer (GET_STATUS through usbfs, a static test program, 2000 in a row) to the Cruzer: 250 us each, best 97 (Alpine: 40, best 21); to the low-speed keyboard behind the hub's TT: 672 (Alpine 737: the bus's time). So ~210 us of our own per transfer, somewhere on usbfs -> rumpusb -> NetBSD xhci -> the interrupt (vfio) -> the completion -> usbfs; a storage command is three. That is the stick's gap; next: timestamps along that path.
- 2026-12-13: The per-transfer cost found: NetBSD's xhci_start sets an Intel controller's interrupt moderation to 250 us (XHCI_IMOD_DEFAULT_LP, a LynxPoint rate); Linux's xhci uses 40 us. RDUSB_LAT (c28e8e0) on the NUC: rumpusb's own path ~4 us (handler 2, callback 2), ~280 us between submit and the interrupt. rumpusb now writes IMOD(0) itself after rump_init (-i USEC, default 40; NetBSD's code unchanged; its driver writes IMOD only at start and resume) (d09828f). NUC, head d09828f: a control transfer 40.1 us (was 250; Alpine 40); a 512-byte read 322 us (was 820; Alpine 213); the stick's reads 20.4/26.6 MB/s (were 17.7/25.1; Alpine 22.3/33.6), writes 7.6/9.7 (were 7.4/7.8; Alpine 9.8/9.9). Left: ~1 ms per 120 KiB command on big reads, ~110 us per small command; EHCI's threshold (NetBSD 2 microframes, Linux 1) not set, as USBCMD is the running driver's.
  Found: a restarted rumpusb (inittab's respawn, or killed by hand) on the NUC's xHCI no longer sees the devices on root ports (the stick, the ESP32-C3, Bluetooth); those behind the external hub come back. That was the 'boot race' above (its first start had failed). Reproducible: kill rumpusb.N; to fix next.
- 2026-12-13: The restart loss fixed (e05cdbd). Not reproduced in QEMU; on the NUC every second restart of the xHCI's rumpusb lost its root ports' devices (1, 3, 5 fine; 2, 4 not): a restart leaves them powered and connected with no change bits, and NetBSD's uhub_explore looks only at ports whose change bits are set (Linux's hub activation treats a connected port without a device as new). rdusb_rescan_roots, after rump_init: each root port connected without a device gets NetBSD's up_reattach and its bus an explore (as usb_needs_reattach; NetBSD's code unchanged; usb.c's softc begins with its bus). NUC, head e05cdbd: six restarts in a row, the stick (nbd0), the ESP32-C3 and Bluetooth back every time. Seen once: the audio device on root port 1 detached and attached again ~4 s after (one extra enumeration on a restart).
- 2026-12-23: parked at low priority: the goals are met. Left: a real replug on the NUC (someone at the box), shared transfer buffers (5) and streams (8), both optional.

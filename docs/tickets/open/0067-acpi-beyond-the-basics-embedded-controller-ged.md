---
id: 0067
type: feature
area: acpi
prio: 3
parent: 
blocked-by:
owner:
created: 2026-11-26
summary: what 0012's interpreter does not drive yet: laptops' EC, hardware-reduced ACPI, hotplug, unset links, suspend
---

# 0067 ACPI beyond the basics: embedded controller, GED, hotplug notify, _SRS, S3

What 0012 (the interpreter, `_PRT`, the power button, GPEs, soft off)
left for later, each on its own:

- The embedded controller (ECDT, PNP0C09, its address space and `_Qxx`
  queries): laptops' battery, lid, hotkeys and thermal readings. (The
  interpreter's side is there, acpi/ec.c, tested on an emulated EC:
  tests/acpi/ec.aml; a real laptop's, and battery and lid to user space,
  are not.)
- Hardware-reduced ACPI (the GED, ACPI0013): done for QEMU's microvm
  (acpi=on): the power button through the GED and soft off, both kernels,
  in regress. cloud-hypervisor and arm64 not tried (neither is here).
- Notify handlers for PCIe and ACPI hotplug (device check, eject): ACPI's done
  for slots on a root bridge (QEMU pc's PIIX4 slots) and behind bridges
  (q35's PCIe root ports, which QEMU hotplugs through ACPI too; the BARs
  in the bridge's windows): tools/hotplugtest.sh. PCIe native hotplug
  (pciehp, the port's own slot registers: real machines' Thunderbolt and
  ExpressCard ports) done too (dev/hotplug.c; NATIVE=1). A bridge
  hot-added with devices behind it, and a kernel driver letting go (none
  can: the eject is refused) not.
- `_PRS`/`_SRS` for an interrupt link the firmware left unset: done
  (tests/acpi/routing.aml).
- Sleep states S3/S4: S3 done for one CPU, no IOMMU and no driver
  holding a device (tools/s3test.sh, pc and q35). Still: more CPUs (park
  the others, start them again), the IOMMU (VT-d's state again), drivers'
  resume (virtio, e1000, AHCI, NVMe: each refuses S3 now), a gated device
  (its owner told), wake sources (the RTC alarm: rtcwake; the keyboard),
  S4 (an image to disk).
- A Mutex's real waiting, when the namespace runs in more than one place.
- A time budget per evaluation: done, see the log.

Done when: a laptop's battery and lid show in user space through the EC;
QEMU's ACPI hotplug (pc's PIIX4 slots) adds and removes a device (done);
a hardware-reduced machine's GED powers off (microvm: done).

## Log

- 2026-11-26: opened.
- 2026-11-26: A time budget and a stack of its own: an evaluation from outside (aml_eval, a table's load) runs on a 64 KiB AML stack (x86-64, acpi/aml_stack.S; budget 56 KiB) and stops after 30 s (ACPICA's loop timeout; checked every 1024 terms). Before, 0032's 8 KiB budget on the kernel stack was ~5 method levels (a level is several eval frames of ~430 bytes): tests/acpi/semantics.aml's recursion failed (a regression of 3c19d4e, now 12 levels and passing, gcc and pxx). tests/acpi/explode.aml (a method calling itself twice, 40 deep: 2^40 calls) is stopped, by the deadline with gcc, by the stack budget with pxx (bigger frames); in regress. acpitest passes on q35 and pc, both kernels.
- 2026-11-26: GED: QEMU microvm (acpi=on, hardware-reduced ACPI) already works: the event device's interrupt, the power button through it as KEY_POWER, soft off; acpitest passes on both kernels; in regress beside q35 and pc.
- 2026-11-27: ACPI PCI hotplug (QEMU pc): a slot's Notify is queued and done after the GPE method; device check adds the slot's new functions (each keeps its place, pci_nth's; one that left keeps its place with id all ones, which no finder matches), gives their BARs addresses (memory below the lowest BAR the firmware placed, above RAM and reserved ranges; I/O past the highest; decoding off), and makes devices/pci0000:00/SLOT with the add uevent (Linux's keys and MODALIAS); a device check finding the slot empty is a surprise removal. Eject request: refused while a kernel driver or a gated device's owner has a function (vfio_unbind first), else decoding and DMA off, the remove uevent, _EJ0. tools/hotplugtest.sh: twice in slot 6 (the first time handed to vfio-pci by driver_override and drivers_probe), QEMU's DEVICE_DELETED both times; gcc and pxx; in regress. acpitest q35/pc and vfiotest IOMMU=1 LIB=1 still pass. Not done: slots behind bridges, pciehp, a hot-added function in an IOMMU group (it gets none, so the gate's IOMMU mode cannot take it).
- 2026-11-27: Hotplug behind bridges: a slot's bus found through its ACPI parents (a root bridge's _BBN, a PCI-to-PCI bridge's secondary bus); BARs placed in the bridge's windows (memory, then prefetchable; I/O), filled from the bottom again once the bus is empty. q35 (an e1000e in a pcie-root-port, which QEMU hotplugs by ACPI): passes twice, the same address each round; the port has no I/O window (the firmware gave it none), so the e1000e's I/O BAR is left unassigned, as Linux would. hotplugtest pc and q35 pass, gcc and pxx; both machines in regress.
- 2026-11-27: PCIe native hotplug (pciehp, dev/hotplug.c): a root or downstream port whose slot says Hot-Plug Capable gets its events on (attention button, presence detect, link state) and its message interrupt (MSI-X, QEMU's pcie-root-port, or MSI; never its shared level line: the event holds it up until the deferred work clears the status, which livelocked the CPU when tried). A card arriving: its slot powered on (power controller, power indicator), the link waited for, its functions added as ACPI's are; the attention button (QEMU's device_del): let go as ACPI's eject (refused while a driver holds it), then the slot powered off, which is when QEMU takes the card. The work goes on until the slot status is quiet, since powering off raises the next events (presence changed, button) inside the handling and the port sends no new message until they are cleared (the second device_add was lost before). The slot code shared with ACPI's (pci_hot_add, pci_hot_remove). hotplugtest MACHINE=q35 NATIVE=1 (ACPI hotplug off: ICH9-LPC.acpi-pci-hotplug-with-bridge-support=off) passes twice, gcc and pxx, in regress; pc and q35 ACPI still pass. _OSC is not asked (QEMU shows the port's HPC only when its ACPI hotplug is off).
- 2026-11-27: Suspend to RAM (S3), stage 1: /sys/power/state "mem" (mem_sleep "[deep]"), power.c then arch/x86_64/suspend.c. Before: _PTS(3); the I/O APICs' entries, every PCI function's configuration (MSI-X tables too) and the ACPI event enables kept; the context saved (s3ctx.S); the FACS's waking vector at the trampoline (0x7000, the APs' own, given an entry; its page tables now kept after boot). Waking (QEMU resets the machine, as firmware does): the trampoline's long mode, CR4, GDT and TSS (busy bit cleared), IDT, syscall MSRs, XCR0, CR3, FS/GS; then PICs, APICs, the clock (going on from where it stood: CLOCK_MONOTONIC leaves sleep out; realtime moved by the CMOS clock's seconds), serial ports, the PS/2 controller, PCI (header top down, command last; MSI, MSI-X, PCIe control; a host or ISA bridge's own registers too: q35's LPC loses its ACPI block's base at reset, and SeaBIOS does not set it), ACPI mode, the enables, _WAK(3). Refused, with the reason: more than one CPU, the IOMMU on, a device a driver holds. tools/s3test.sh: two rounds, woken by QMP system_wakeup; after each, a sleep's length, the realtime clock moved on, a pipeline, a line typed on the serial port. pc and q35, gcc and pxx; in regress. acpitest, native hotplug (made to wait 2 s before its power off: QEMU's DEVICE_DELETED came after the guest had gone, 1 in 4) and SMP boot still pass.
- 2026-11-27: S3 with more than one CPU: the others parked by NMI (a CPU waiting for the big lock has interrupts off), each keeping its context, page tables, FS/GS and its process's FPU state in the handler, caches written back, halted (marked offline so no TLB message waits on it); after the wake each is started again by INIT/SIPI through the trampoline into s3_ap_wake (its GDT/TSS, IDT, syscall MSRs, CR4, XCR0, CR3, FS/GS, local APIC) and returns from its NMI: whatever it ran goes on. pm_suspend moves the caller to CPU 0 (the one the firmware wakes). tools/s3test.sh SMP=n: every CPU runs after each wake, the monotonic clock agrees across them, a process doing floating point on CPU 1 all through the sleep goes on with right results; passes with 4 CPUs on pc and q35, gcc and pxx; in regress (q35, 4 CPUs). Left: the IOMMU, drivers' resume, wake sources, S4.
- 2026-11-27: S3 with the IOMMU on: vtd.c's iommu_resume (as Linux's init_iommu_hw): the units come back reset (GSTS 0 on QEMU's wake), their tables still in RAM: the invalidation queue, the interrupt remapping table, fault reporting, the root table, a global flush, translation on, remapping on, before the I/O APIC entries and MSIs (remapped handles) are put back. s3test IOMMU=1 (q35, VT-d with interrupt remapping): passes with 4 CPUs, gcc and pxx; in regress (IOMMU=1 SMP=4). Left: drivers' resume, wake sources, S4.
- 2026-11-27: Drivers' resume, first: pci_set_pm (a kernel driver's suspend and resume hooks for its device); pm_suspend refuses only a driver without them (said which) or a gated device a driver process has open (vfio_busy: it cannot be told yet), quiets each, and after the wake (the configuration space back already) calls each resume. e1000 (e1000, e1000e, igb): the device set-up split out (hw_setup), run again on resume with the address found at boot; suspend masks its interrupts, stops receive and send. s3test NIC=model: a fetch from a host web server through the card before and after each wake; e1000 (pc), igb (q35), e1000e with VT-d and 4 CPUs, gcc and pxx; in regress (e1000e, IOMMU, 4 CPUs). Left: virtio (net, blk), AHCI, NVMe; the gate's owners told; wake sources; S4.
- 2026-11-27: virtio resumes: vio_stop (reset: quiet) and vio_restart (as vio_open left it, the structures found already; MSI-X's config vector off again), then each driver negotiates and sets up its queue(s) again. virtio-blk's suspend waits for the request under way and holds the disk busy until the wake (a request then waits, does not fail); virtio-net's gives its receive buffers again. s3test DISK=virtio|virtio1|ahci|nvme (a reader at the disk through the sleep; its first sector read back, a new word written and read back after each wake) and NIC=virtio1: legacy (line interrupt) and 1.x (MSI-X, with VT-d and 4 CPUs), gcc and pxx; both in regress.
- 2026-11-27: AHCI resumes: per controller, suspend waits for each disk's command under way, holds it, flushes its write cache (a drive may lose its power asleep), stops the port, interrupts off; resume turns AHCI on, waits for each port's link (a COMRESET through SControl if it does not come), starts its engine on its memory again, interrupts on, lets the disks go. s3test DISK=ahci: pc, and q35 with VT-d and 4 CPUs, gcc and pxx; in regress. (s3test's write now from a file: a pipe gave dd half the word now and then, padded out: 2 runs in 12 failed so.)
- 2026-11-27: NVMe resumes: the set-up split out (bring_up: reset, admin queues, on, the queue count, the I/O pair; identify at boot only); suspend waits for the command under way, holds the controller, gives it the normal shutdown notification (its cache kept, as at power off); resume brings it up again. s3test DISK= takes several ("nvme ahci virtio1": each its image, a reader at each, each read and written after every wake): every kernel driver at once with e1000e, VT-d and 4 CPUs passes, gcc and pxx; in regress (replacing the AHCI-only and e1000e-only runs). With that every PCI driver the kernel has resumes; left: the gate's driver processes told (a gated device open still refuses), wake sources (RTC alarm, keyboard, lid/power button), S4, real hardware.
- 2026-11-27: Wake by the clock's alarm (rtcwake): the CMOS alarm (hour, minute, second; AIE) set from dev/rtc.c's alarm (RTC_WKALM_SET/RD, RTC_ALM_SET/READ, RTC_AIE_ON/OFF; sysfs's /sys/class/rtc/rtc0/wakealarm: seconds, +N, 0, EBUSY over an armed one; device/power/wakeup 'enabled'); at sleep time an armed alarm sets ACPI's RTC_EN (its status cleared first); one that went off is no longer armed. s3test WAKE=rtc (no system_wakeup: QEMU's WAKEUP by itself): round 0 by wakealarm, then BusyBox's rtcwake -d rtc0; pc and q35, gcc and pxx; in regress. No day alarm register used yet (FADT DAY_ALRM): an alarm more than a day ahead goes off at that time of day, as Linux's without one. Left: power button and keyboard wake, the gate's driver processes, S4.
- 2026-11-27: The alarm's day and month: the FADT's DAY_ALRM/MON_ALRM CMOS registers set with the time when it names them; an alarm further ahead than the registers reach (a day without a day register, the month with one, the year with both) refused with EINVAL (sysfs wakealarm and RTC_WKALM_SET), as Linux's, so none goes off early. s3test WAKE=rtc checks a 2-day alarm is refused (QEMU names no day register); gcc and pxx.

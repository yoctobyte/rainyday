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
- Sleep states S3/S4 (needs the wake vector and device suspend).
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

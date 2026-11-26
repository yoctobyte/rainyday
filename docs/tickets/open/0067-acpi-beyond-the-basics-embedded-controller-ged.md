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
  queries): laptops' battery, lid, hotkeys and thermal readings.
- Hardware-reduced ACPI (the GED, ACPI0013: cloud-hypervisor, arm64).
- Notify handlers for PCIe and ACPI hotplug (device check, eject).
- `_PRS`/`_SRS` for an interrupt link the firmware left unset.
- Sleep states S3/S4 (needs the wake vector and device suspend).
- A Mutex's real waiting, when the namespace runs in more than one place.
- A time budget per evaluation (a method that loops forever holds the
  big lock; 0032 bounded its stack, not its time).

Done when: a laptop's battery and lid show in user space through the EC;
QEMU's ACPI hotplug (pc's PIIX4 slots) adds and removes a device;
cloud-hypervisor's GED powers off.

## Log

- 2026-11-26: opened.

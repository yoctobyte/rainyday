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
- Notify handlers for PCIe and ACPI hotplug (device check, eject).
- `_PRS`/`_SRS` for an interrupt link the firmware left unset: done
  (tests/acpi/routing.aml).
- Sleep states S3/S4 (needs the wake vector and device suspend).
- A Mutex's real waiting, when the namespace runs in more than one place.
- A time budget per evaluation: done, see the log.

Done when: a laptop's battery and lid show in user space through the EC;
QEMU's ACPI hotplug (pc's PIIX4 slots) adds and removes a device;
a hardware-reduced machine's GED powers off (microvm: done).

## Log

- 2026-11-26: opened.
- 2026-11-26: A time budget and a stack of its own: an evaluation from outside (aml_eval, a table's load) runs on a 64 KiB AML stack (x86-64, acpi/aml_stack.S; budget 56 KiB) and stops after 30 s (ACPICA's loop timeout; checked every 1024 terms). Before, 0032's 8 KiB budget on the kernel stack was ~5 method levels (a level is several eval frames of ~430 bytes): tests/acpi/semantics.aml's recursion failed (a regression of 3c19d4e, now 12 levels and passing, gcc and pxx). tests/acpi/explode.aml (a method calling itself twice, 40 deep: 2^40 calls) is stopped, by the deadline with gcc, by the stack budget with pxx (bigger frames); in regress. acpitest passes on q35 and pc, both kernels.
- 2026-11-26: GED: QEMU microvm (acpi=on, hardware-reduced ACPI) already works: the event device's interrupt, the power button through it as KEY_POWER, soft off; acpitest passes on both kernels; in regress beside q35 and pc.

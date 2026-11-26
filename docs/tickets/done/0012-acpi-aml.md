---
id: 0012
type: feature
area: acpi
prio: 50
parent:
blocked-by:
owner:
created: 2026-11-15
summary: The AML interpreter: PCI interrupt routing, the power button, soft off.
---

# 0012 ACPI: the AML interpreter

State: done. The interpreter, PCI interrupt routing, the power button,
GPEs and soft off (2026-11-15), gcc and pxx; hardened by 0032. What is
next is ticket 0067.

Real PCs describe much of their hardware only in AML (the byte code in
the DSDT and SSDTs): how PCI interrupt pins reach the I/O APICs (`_PRT`),
the power button, the lid and battery, thermal zones, PCIe hotplug,
suspend. Until now the kernel read the tables and found `\_S5` by its
pattern. Linux, the BSDs and Windows run the AML; firmware is tested
against Windows (`_OSI`), so that is what Rainyday answers like.

Done when: the namespace of real machines' tables loads and initialises
without errors; PCI INTx routes match Linux's on the same machine; in
QEMU (pc and q35) PCI interrupts take `_PRT`'s routes, the power button
reaches user space as `KEY_POWER`, and power-off goes through `_PTS` and
`\_S5`.

## How it is built

- Written from the ACPI 6.5 specification (chapters 5, 19 and 20). No
  other interpreter's source was read. ACPICA's `iasl` compiles the test
  ASL and its `acpiexec` was run as a black box, to check that the tests'
  expectations are what other systems see; both are host tools, not part
  of Rainyday.
- `kernel/acpi/aml.c`: objects (reference counted), the namespace, the
  interpreter. Code runs straight from the table: a term is decoded and
  done in one pass, a branch not taken is stepped over by its package
  length. Operation regions in memory, I/O and PCI configuration space,
  table regions; other spaces through handlers (`aml_set_space`); fields,
  index and bank fields, buffer fields, the update rules; Load and
  LoadTable; `_OSI` (Windows's strings), `_OS`, `_REV` 2, `\_GL` with the
  FACS global lock. A While that runs 5 s is stopped; methods nest 48 deep.
- `kernel/acpi/aml_os.h`: everything the interpreter needs from its host.
  The kernel's is `arch/x86_64/acpi_os.c`; `tools/amltest` has one for
  the build host.
- `kernel/acpi/acpi_ns.c` (portable): `_REG` for memory, I/O and PCI;
  `\_SB._INI` and each device's `_INI` as its `_STA` allows; `_PIC`;
  every `_PRT` (root bridges by `_BBN`/`_SEG`, PCI-to-PCI bridges by their
  secondary bus), link devices by their `_CRS` (IRQ and Extended
  Interrupt descriptors); `\_Sx` and `_PTS`.
- `arch/x86_64/acpi_aml.c`: the kernel's use of it (the FADT's fixed
  hardware is x86's). Tables from the RSDT/XSDT
  (`acpi_find_table`). `acpi_pci_gsi()`: a pin through `_PRT`, or for a
  bus without one, through the bridge above it with the pin swizzled.
  `dev/pci.c` and the device gate's INTx use it; GSIs from 16 get a
  vector each, shared, level and active low (`irq_register_pci`). The
  SCI: into ACPI mode (SCI_EN), the fixed power button (or a PNP0C0C
  device's Notify 0x80) as `KEY_POWER` on a "Power Button" input device
  (as Linux names it), GPEs with an `_Lxx`/`_Exx` method on (one that
  fires without end is left off). The SCI handler only notes and masks;
  the methods run from the scheduler (`defer_register`, `defer_raise`).
- Unit `AML` (on in `pc`, off in `microvm`); `acpi=noaml` turns it off at
  boot.

## Tests

- `tests/acpi/semantics.asl`: self-checking methods (arithmetic, logic,
  strings and buffers, conversions, packages and references, control
  flow, recursion, `RefOf` arguments, Switch, method-local names, fields).
  `\MAIN` returns 0 on acpiexec and on Rainyday's interpreter. The compiled
  `semantics.aml` is kept (regenerate: `iasl -f semantics.asl`).
- `tools/amltest`: the interpreter on the host, gcc or pxx, over any
  tables (`amltest DSDT SSDT...`): on the X79 workstation's own (40 KB
  DSDT, 840 KB of SSDTs: 10,461 objects, 1,935 methods) it loads and
  initialises with no errors, and every INTx route of a device that uses
  one matches Linux's (both I/O APICs). Its output is the same built by
  gcc and by pxx. No objects leak across evaluations.
- `tools/acpitest.sh KERNEL BUSYBOX` (MACHINE=q35|pc): the namespace
  loads, QMP `system_powerdown` arrives as KEY_POWER (`inputtest power`),
  and `reboot(RB_POWER_OFF)` turns QEMU off through `\_S5`.
- `tools/regress.sh acpi`: all of these, both kernels, both machines.

## Next

- The embedded controller (ECDT, PNP0C09, its address space and `_Qxx`
  queries): laptops' battery, lid, hotkeys and thermal readings.
- Hardware-reduced ACPI (the GED, ACPI0013: cloud-hypervisor, arm64).
- Notify handlers for PCIe and ACPI hotplug (device check, eject).
- `_PRS`/`_SRS` for an interrupt link the firmware left unset.
- Sleep states S3/S4 (needs the wake vector and device suspend).
- A Mutex's real waiting, when the namespace runs in more than one place.

## Log

- 2026-11-18: moved into the ticket folders (status was the State line above).
- 2026-11-26: open -> done. done-when met: the X79's tables load with no errors and its INTx routes match Linux's (tools/amltest); QEMU pc and q35 take _PRT's routes, KEY_POWER and _S5 (tools/acpitest.sh). The 'Next' list moved to 0067.

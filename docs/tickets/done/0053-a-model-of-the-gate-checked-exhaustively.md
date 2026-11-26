---
id: 0053
type: feature
area: gate
prio: 88
parent: 0051
blocked-by:
owner:
created: 2026-11-18
summary: the gate's protocol (open, BARs, DMA maps, interrupts, close, revoke) as a small model, every interleaving explored, a hostile driver included: no driver reaches another's memory
---

# 0053 A model of the gate, checked exhaustively

A small explicit-state model in Python (no new tools: no Java on
plexus for TLA+ or Alloy), in docs/assurance/gate-model.py: devices,
groups, containers, driver processes, BAR mappings, DMA mappings (IOMMU
or not), interrupts (MSI, INTx, remapping), open/close/exit/revoke, and
a hostile driver that may do anything the system calls allow. Every
reachable state up to a bound, checked for:
- a driver's device's DMA reaches only memory its process mapped for it
- a driver's interrupts reach only its own eventfds; none it can forge
- nothing a closed or dead driver had is still reachable by its device
- a group opens once; a device is never in two drivers' hands
Each property violated on purpose once (the model's own test).

Then: the C (dev/vfio.c) read against the model, step by step; each
difference is a ticket. 0033 and 0034 are fixed against it.

Done when: the model runs in seconds, finds the violations planted, and
the differences from vfio.c are tickets or fixed.

## Log

- 2026-11-18: opened.
- 2026-11-18: First model: docs/assurance/gate-model.py (python3, ~1 min). As the code is it breaks in two modes: IOMMU without remapping (an untrusted driver's device raises the kernel's interrupts: no cap rule) and an I/O APIC missing from the DMAR (its entries check no source: any device, owned or not, raises them). With the fix (cap unless remapping; remapping off unless every I/O APIC is known) every mode holds; six planted bugs are each found. Reading vfio.c for it: 0056 (DMA pages and fork).
- 2026-11-26: the C read against the model (vfio.c, vtd.c; an independent read). Three differences, all fixed: (1) a BAR mapping outlived the device: uvm_map_device kept only the address, so a driver that closed its descriptors but kept the mapping, or a client mapping a server's VRAM through dri or a dma-buf, or /dev/fb0 in a card's memory, still reached the device after it went to another driver (its registers: its DMA into the new owner's domain). A device region now holds the gated device's file (vma->file, taken again by fork and mremap, dropped with the region): the device is not released, and its group does not open again, while any mapping of it exists. (2) the group opened again while its device descriptor was still held (only group_open was looked at), and the next holder got the old container: now EBUSY while either is open. (3) vtd.c kept 8 gated devices out of pass-through, the gate takes 16: the 9th on were untranslated until first owned; now 64. vfiotest checks (1) and (2); its own reopen left BAR 0 mapped and was refused, as it should be. The model has no BAR mappings; with (1) a mapping is the device's descriptor for the model's purposes.
- 2026-11-26: the model brought up to the code and back under a minute: the default run is the rules as the C has them now (--old: before 0033 and 0053). New: a driver's BAR mapping (its registers: it drives the device through them as through the descriptor; a process mapping a device it does not hold breaks the promise), the device held by its descriptor or a mapping, and a second world, one device whose node two untrusted users share (the group opening once, the device in one driver's hands). Plants for both 0053 bugs (a mapping not holding the device; the group reopened while the device is held): each found, as are the six before. Faster: states are tuples (itemgetter), the pool's two vectors folded (a state and its swap are one), and the trusted bystander R does only what can matter (no DMA maps; bus mastering only where it still counts). 34 s for every mode of both worlds (5 min before the pruning); --plant 2 min. In regress as the model section.
- 2026-11-26: open -> done. done: the model runs in about half a minute, finds every planted bug, and the C's differences from it are fixed (4c543b2).

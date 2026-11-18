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

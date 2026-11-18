---
id: 0002
type: chore
area: arch
prio: 50
parent:
blocked-by:
owner: 
created: 2026-11-14
summary: Drivers reach hardware through small helpers (port, MMIO, PCI config, DMA), never an instruction of their own.
---

# 0002 Hardware helpers: no port or MMIO instruction in drivers

State: done

Drivers reach registers through helpers (`ioread32`/`iowrite32` on MMIO,
port access where a bus has ports, PCI configuration space, DMA memory
with its bus address). PCI itself becomes a portable unit (`dev/pci`)
over a per-arch configuration-space accessor. Needed so the same drivers
build for boards whose buses are not x86's.

Done when: `dev/` and `net/` contain no `inb`/`outb` or raw volatile
register access outside the helpers; regression green.

## What was done

- `asm/io.h`: `readb/w/l/q` and `writeb/w/l/q` (Linux's names and
  argument order) for memory-mapped registers; port I/O (`inb`...) stays
  there too. Arches without port I/O map PCI I/O space into memory and
  implement these on it, as Linux does, so legacy virtio's port access is
  allowed to stay.
- `dev/dma.h`: `dma_addr(p)`, the bus address of kernel memory a device
  reads or writes. Every driver uses it instead of `image_phys`; the
  IOMMU (0010) keeps the kernel's own devices pass-through, so this stays
  the physical address for them.
- PCI split: `dev/pci.c` (finding devices, capabilities, BARs, MSI and
  MSI-X setup) is portable; the arch gives configuration-space access,
  the presence probe and the MSI message (`asm/pci.h`,
  `arch/x86_64/pci.c`).
- AHCI and e1000 map their registers with `ioremap` instead of the direct
  map, so their BARs may now lie above 4 GiB (common on real machines).
- Ring memory shared with a device (virtio's used index, NVMe completion
  entries) is still read through `volatile` pointers: it is memory, not a
  register.

## Noted for real hardware

`ioremap` below 4 GiB returns the direct map, whose pages are cacheable
in the page tables; on PCs the firmware's MTRRs make the PCI hole
uncached, so this works, but a PAT-based uncached mapping would not
depend on the firmware.

## Log

- 2026-11-18: moved into the ticket folders (status was the State line above).

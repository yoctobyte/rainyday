# 0002 Hardware helpers: no port or MMIO instruction in drivers

State: open

Drivers reach registers through helpers (`ioread32`/`iowrite32` on MMIO,
port access where a bus has ports, PCI configuration space, DMA memory
with its bus address). PCI itself becomes a portable unit (`dev/pci`)
over a per-arch configuration-space accessor. Needed so the same drivers
build for boards whose buses are not x86's.

Done when: `dev/` and `net/` contain no `inb`/`outb` or raw volatile
register access outside the helpers; regression green.

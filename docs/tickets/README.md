# Tickets

One file per piece of work: what, why, and when it is done. The state is
in the file's first lines (open, in progress, done with the commit).
Plan and reasons: `docs/design.md`. Order: the numbers, roughly; 1-4 set
up the structure the driver work (5-11) builds on.

| # | Ticket | State |
|---|---|---|
| 0001 | Arch boundary: portable code includes only `asm/` | done |
| 0002 | Hardware helpers: no port or MMIO instruction in drivers | done |
| 0003 | Units and profiles in the build; `#ifdef` rule | done |
| 0004 | The `micro` profile compiles for a 32-bit target | in progress |
| 0005 | Memory management as two units (MMU, no MMU) | in progress |
| 0006 | Locking primitives per arch | in progress |
| 0007 | `/dev/fb0`, evdev and `uinput` | done |
| 0008 | The device gate (VFIO-style) with per-user ownership | done (no IOMMU) |
| 0009 | Investigate NetBSD rump kernels for USB | done |
| 0010 | IOMMU: Intel VT-d, optional | done |
| 0011 | First userland driver: USB keyboard and mouse | done (own xHCI + HID) |
| 0012 | ACPI: the AML interpreter (routing, power button, soft off) | in progress |
| 0013 | Network: several interfaces, TUN/TAP, NetBSD's drivers through rump | open |
| 0014 | The ESP32-S3 port | in progress (boots to init in QEMU) |

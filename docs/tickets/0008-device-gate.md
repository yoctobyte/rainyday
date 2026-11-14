# 0008 The device gate (VFIO-style)

State: open (design first)

Let a process own a PCI device: its BARs mapped, DMA memory with bus
addresses, MSI/MSI-X or line interrupts delivered as an eventfd, reset
on release. Follow Linux's VFIO ABI where it fits (so DPDK/SPDK-style
programs could run), else UIO's. Ownership by uid: a device is handed to
a driver user by an admin step; the kernel's own driver lets go first.
Policy without an IOMMU per `docs/design.md` (trusted driver users only,
logged; a strict mode refusing DMA).

Done when: a test program in `user/` takes over a QEMU device (e.g. a
second virtio or NVMe disk), reads a block through its own queue with
interrupts, and gives the device back; a user who does not own the
device is refused.

What rump's PCI hypercalls need (`docs/rump-usb.md`, section 3b), so
the gate must offer: configuration-space reads and writes, a BAR mapped
into the process, an interrupt delivered to a thread, DMA memory that is
contiguous, aligned as asked and does not cross a 64 KiB boundary (or
the boundary asked for), with its bus address; and a lookup from a
virtual address in that memory to its bus address.

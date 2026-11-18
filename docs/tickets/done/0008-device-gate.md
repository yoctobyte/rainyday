---
id: 0008
type: feature
area: gate
prio: 50
parent:
blocked-by:
owner: 
created: 2026-11-14
summary: The device gate: a VFIO-style interface that gives a driver process its device, with per-user ownership.
---

# 0008 The device gate (VFIO-style)

State: done without an IOMMU (2026-11-14); the IOMMU side is 0010.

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

## Done

Linux's VFIO ABI, its no-IOMMU mode (`dev/vfio.c`, unit VFIO):

- `vfio-pci.ids=VVVV:DDDD[,...]` keeps devices from the kernel's drivers
  (`pci_find*` skip them). Each is a group, `/dev/vfio/noiommu-N` (root,
  0600: an admin hands it over with `chown`), plus the container
  `/dev/vfio/vfio`. Opening a group needs CAP_SYS_RAWIO: the trusted
  driver user of `docs/design.md`. `vfio.enable_unsafe_noiommu_mode=0`
  refuses them all. The boot log says which devices are gated and that
  their DMA reaches all memory.
- Device file: GET_INFO, GET_REGION_INFO (BARs, config space), pread and
  pwrite at `index << 40` (BAR and ROM addresses, MSI and MSI-X kept by
  the kernel), mmap of memory BARs (uncached), GET_IRQ_INFO, SET_IRQS
  for MSI and MSI-X to eventfds (and loopback triggers), RESET by FLR.
  Release: interrupts off, no bus mastering or decoding, FLR.
- DMA memory: `MAP_HUGETLB` (private, 2 MiB pieces, physically contiguous,
  present from the start) and `/proc/<pid>/pagemap` (frame numbers for
  CAP_SYS_ADMIN), as DPDK does without an IOMMU.
- On the way: MSI vectors with a context and freeable, 64 of them;
  `eventfd_signal`; contiguous frames in the frame allocator.
- `user/vfiotest.c`: a small NVMe driver through the gate (admin queue,
  identify, I/O queues, read block 0 with MSI-X interrupts), give back,
  reopen and see it reset; refused to a non-owner (EACCES), to an owner
  without CAP_SYS_RAWIO (EPERM), and to a second opener (EBUSY). Passes on
  both kernels. Runs in the quick check (where it says "no device").

Later (2026-11-14): line interrupts (INTx) as Linux has them: masked
(command register bit 10) when this device asserts its shared line,
unmasked by the driver (ACTION_UNMASK); ACTION_MASK too. The reset now
puts the configuration space back (FLR clears the BARs). `vfiotest intx`
passes with and without the IOMMU.

## Not yet

- Handing over a device a kernel driver already has (unbind at run time),
  and `/sys/bus/pci/.../iommu_group`, `/sys/kernel/iommu_groups`.
- Multiple MSI vectors (MSI, not MSI-X).
- Seccomp profiles and per-driver users: policy, when the first driver
  (0011) runs.

## Log

- 2026-11-18: moved into the ticket folders (status was the State line above).

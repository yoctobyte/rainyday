---
id: 0178
type: feature
area: arch
prio: 70
parent: 0167
blocked-by:
owner:
created: 2026-12-22
summary: The kernel on 64-bit little-endian POWER (POWER9 up, radix tables, as a PAPR partition), on arch/common
---

# 0178 ppc64le: boot to a shell on QEMU pseries

The fourth port on arch/common, after aarch64, riscv64 and loongarch64 (0167,
0175, 0177), and the first whose user ABI is not asm-generic's.

Entered from Open Firmware as Linux's kernel is; its device tree flattened by
prom.c; radix page tables, the kernel's as process 0's, a program's under a
process number each CPU has for itself, TLBIEL and messages between CPUs
(arch/common/tlb.c, LoongArch's moved there); a program's memory out of the
kernel's reach but in uaccess.S (AMR, IAMR); interrupts by XICS, the console by
hypervisor calls, PCI's configuration space, the clock and the other CPUs' start by
RTAS. Powerpc's own system call numbers, error convention, ioctl numbers,
struct termios, open flags, socket options, System V structures, signal frame,
register sets and vDSO: made into the common ones at the arch's edge (abi.c).

Not here: MSI (RTAS wants the device before it gives a number; lines only); DMA
past the default window's 1 GiB but for virtio; client-architecture-support (so a real
hypervisor may give hash tables: QEMU without it starts radix as asked);
XIVE; SCV; MMA; machines without a hypervisor (powernv).

Done when: tools/archtest.sh ppc64le and the quick list of tools/units.sh pass.

## Log
- 2026-12-22: written; the four boot machines pass (POWER9 with 1 and 4 CPUs, POWER10, PCI with virtio, NVMe, AHCI, e1000).

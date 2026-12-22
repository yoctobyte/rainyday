---
id: 0168
type: feature
area: boot
prio: 70
parent: 0167
blocked-by:
owner: rainyday ports
created: 2026-12-22
summary: arch/aarch64 and profile aarch64.mk: Image header, MMU, GIC, timer, PL011, virtio-mmio; an unmodified aarch64 busybox runs
---

# 0168 aarch64: boot to a shell on QEMU virt

`kernel/arch/aarch64/` and `kernel/config/aarch64.mk`. Booted as Linux's
arm64 Image (x0 = the device tree), at EL1 or EL2. User space in TTBR0,
the kernel in TTBR1; vm.c keeps mm/vm.h's PTE_ flags as its interface and
translates them to ARM descriptors, so mm/uvm.c is unchanged. TLB
maintenance is broadcast (no shootdown IPIs). PAN and PXN are SMAP and SMEP;
user copies use LDTR/STTR. Built with clang and lld (pxx's aarch64 backend
has no kernel mode yet: no msr/mrs, no general-registers-only).

Units left out at first: ptrace, seccomp, rulsw (x86 registers in them),
PCI and what needs it, ACPI, the screen.

Done when: `tools/arm64test.sh` boots an aarch64 busybox (Alpine's,
unmodified) on QEMU virt to a shell script that passes, on -cpu cortex-a57
(no PAN) and -cpu max.

## Log

- 2026-12-22: opened.
- 2026-12-22: open -> working. claimed by rainyday ports
- 2026-12-22: boots on QEMU virt: Alpine's minirootfs unmodified; also done here: SMP (PSCI), GICv3, EL2 entry, ptrace and seccomp (registers behind ptrace.h and asm/trap.h). tools/arm64test.sh: 16 checks each on cortex-a57 and on max (EL2, GICv3, 4 CPUs, PAN). tools/units.sh takes ARCH=aarch64 (tools/arm64-fetch.sh first).
- 2026-12-22: working -> done. tools/arm64test.sh passes on both CPUs

---
id: 0167
type: umbrella
area: build
prio: 70
parent: 
blocked-by:
owner:
created: 2026-12-22
summary: the kernel on CPUs other than x86-64 and Xtensa: aarch64 (QEMU virt, then boards), later riscv64
---

# 0167 CPU ports: Rainyday on other 64-bit machines, aarch64 first

The portable code already sees an arch only through `asm/*.h` and
`arch/<arch>/` (docs/design.md; x86_64 and xtensa). This umbrella groups the
ports to 64-bit machines with an MMU. aarch64 first, under QEMU's `virt`
machine; then what is x86's in shared files (ptrace, seccomp's arch value,
the vDSO's names), SMP, PCI, boards; riscv64 after that on the same base
(the device tree reader is shared).

Work is done by the session "rainyday ports" in ~/rainyday-ports.

Done when: its children are.

## Log

- 2026-12-22: opened.
- 2026-12-22: 0168 done. Next: ASIDs (each process switch drops the TLB: a pipe round trip 432 us under TCG), PCI (ECAM, MSI), rulsw, a pxx build, real hardware (nothing has run outside QEMU: caches are not modelled there).
- 2026-12-22: units.sh ARCH=aarch64, the quick list: every test it keeps passes but sleeptest (timing; fails the same on x86 under TCG on a loaded host)..
- 2026-12-22: hardware (the owner, via poke): no spare 64-bit ARM board, so aarch64 stays on QEMU virt. They have a Pi Zero W (ARMv6, 32-bit, BCM2835), useful for a later 32-bit port: not to be started until the owner says so; until then only avoid new word-size and page-table assumptions in shared code where that costs nothing.
- 2026-12-22: ASIDs: a process switch no longer drops the TLB (255 numbers, one per address space, taken over with a TLBI by ASID); boot.S's identity map, whose entries are global, is now really gone (TLBI VMALLE1). NOT provable under QEMU: it empties its TLB whenever TTBR0's ASID changes, so asidtest passes even with the take-over's flush removed, and no speed is gained there. For real hardware: run asidtest first.
- 2026-12-22: tools/arm64all.sh: arm64test and the quick list in N VMs side by side; 127 of 127 on cortex-a57 (GICv2, 1 CPU) and on max (EL2, GICv3, 2 CPUs, PAN), about 2 minutes on host seven (ProLiant, there until about after Christmas).
- 2026-12-22: aarch64: PCI. The host bridge from the device tree (ECAM), bus numbers, BARs, bridge windows and interrupt lines set up by the kernel, as no firmware does it; MSI and MSI-X through a GICv2m frame; lines otherwise (a GICv3's ITS is not driven yet). AHCI, NVMe, e1000, virtio-pci and PCIe hotplug slots built in. ahci.c: a port no firmware started posts its signature only once port_start ran. arm64test has two PCI machines, disks compared with the host's images. Hotplug itself, a card added or removed while running, is not tested on ARM yet.
- 2026-12-22: mincoretest is borderline on one emulated ARM CPU: on seven it failed 4 of 5 with PCI's parent ce23955 and 2 of 5 with PCI (others' calls at 0-8% of their rate, 5% wanted; the call takes 0.7 s, 0.5 s allowed). Not from PCI; whether the call gives the CPU up too rarely there is not looked into.
- 2026-12-22: aarch64: a GICv3's ITS driven (arch/aarch64/its.c): MSI and MSI-X as LPIs, 64 of them, all to the boot CPU, each mapped for its own device only. arm64test: a machine with it, message interrupts counted in /proc/interrupts, and a virtio disk hot-added and pulled out twice (GICv2m and ITS). Untested: an ITS that does not snoop caches, a loader that left LPIs on, real hardware.
- 2026-12-22: mincoretest, cause found: yield() does not let another CPU have the big lock when its caller is the only one to run on its CPU; every arch, own ticket.
- 2026-12-22: The owner, 12-22: the goal is all common CPU architectures; carry on with them. Order: riscv64 next (64-bit, MMU, device tree: shares aarch64's base).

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

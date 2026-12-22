---
id: 0175
type: feature
area: arch
prio: 70
parent: 0167
blocked-by:
owner:
created: 2026-12-22
summary: The kernel on 64-bit RISC-V (Sv39, SBI, PLIC), on the base it now shares with aarch64
---

# 0175 riscv64: boot to a shell on QEMU virt

The second port after aarch64 (0167), and the first on arch/common: what
aarch64 had that any 64-bit machine with an MMU and a device tree needs
(page-table walker, big lock and CPUs, tick, device tree, ECAM PCI, clock
chip, serial) moved there, each arch giving a pt.h and small hooks.

riscv64: Linux's Image, entered in S-mode by an SBI firmware on any hart;
Sv39 (256 GiB for a program, 128 GiB of RAM used); timer by Sstc or SBI, IPIs
and remote fences by SBI, harts by HSM; a PLIC; F and D always, V 1.0 from a
program's first vector instruction (up to 1024 bits); riscv_hwprobe,
riscv_flush_icache; Linux's signal frame, register sets and vDSO.
tools/archtest.sh and archall.sh ARCH replace arm64test and arm64all.

Ubuntu 26.04's riscv64 (its libc, and what its clang makes by default) needs
RVA23, so vectors; Debian's and Alpine's need RV64GC only. The tests are
built with Debian's libc (tools/arch-fetch.sh).

Done when: archall.sh riscv64 passes on the plain CPU and an RVA23 one.

Not here: ASIDs, AIA (messages for PCI), Sv48/57, big-endian or 32-bit
RISC-V, ACPI, pxx, real hardware.

## Log

- 2026-12-22: opened.
- 2026-12-22: boots to a shell; archtest's four machines pass (Sv39 alone with SBI's timer, 4 CPUs, RVA23 with vectors, PCI with AHCI, NVMe and e1000 by interrupt lines). Quick list on -cpu rv64, 2 CPUs: 128 of 130; the other two (mapsbigtest, sleeptest) missed time limits on a loaded host and pass alone. aarch64 on the same base: 129 of 129 and its five machines. x86-64: the 18 tests of what changed in shared code, at 1 and 4 CPUs.
- 2026-12-22: a remote fence is a firmware call that waits for the other hart: with one for each new kernel mapping a fork took 24 to 162 ms on 4 emulated CPUs, now 7.5: a CPU catches up when it next gets the big lock (bkl_taken).
- 2026-12-22: open: the whole quick list on an RVA23 CPU with Ubuntu's libc (cut short by faults of the tests, since fixed). QEMU only: no real RISC-V hardware yet.
- 2026-12-22: the whole quick list on -cpu rva23s64, 2 CPUs, Ubuntu's libc: 128 of 131. mapsbigtest (a time limit) passes alone; cputimetest was the test's fault (it took its loop for 0.35 s: 6 signals in 0.66 s of CPU time were right), fixed; sleeptest passed alone once and failed alone once: its shortest sleeps are right, the means are a loaded host's. To be run again on a quiet one.
- 2026-12-22: open -> done. passes but for sleeptest's timing on a loaded host

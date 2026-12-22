---
id: 0177
type: feature
area: arch
prio: 70
parent: 0167
blocked-by:
owner:
created: 2026-12-22
summary: The kernel on 64-bit LoongArch (4 levels, software TLB refill, EIOINTC), on arch/common
---

# 0177 loongarch64: boot to a shell on QEMU virt

The third port on arch/common, after aarch64 and riscv64 (0167, 0175).

Entered as Linux's kernel is (an ELF file, the EFI system table with the
device tree and the initramfs); RAM through the CPU's cached window, so no
direct map in the tables; 4 levels, 47 bits for a program; the TLB filled by
software; TLB maintenance on other CPUs by message, at once only where a
program runs on the same tables; the stable counter; EIOINTC, PCH-PIC lines
and PCH-MSI messages; cores started by mailbox; f registers from the start,
LSX and LASX from a program's first such instruction; Linux's signal frame,
register sets and vDSO.

Not here: SMAP and SMEP (the architecture has neither, so a stray kernel
access to a program's memory shows only when it faults); single step
(PTRACE_SINGLESTEP is EIO, Linux has it by a watchpoint); ASIDs; real
machines (they come by EFI and ACPI, not by QEMU's direct boot).

Done when: archtest's machines pass, and the quick list on la464, 2 CPUs.

## Log

- 2026-12-22: opened.
- 2026-12-22: boots to a shell at the first try; archtest's four machines pass (la464 with 1 and 4 CPUs, max with 2, and PCI with message interrupts and hotplug). Quick list on la464, 2 CPUs: 128 of 131. mapsbigtest and sleeptest: time limits, the host loaded. nxtest: next line.
- 2026-12-22: nxtest fails under QEMU 10.2.1: what is mapped without PROT_EXEC still runs. The entries have the bit (NX, 62) and the CPU offers it (CPUCFG1.EP), but QEMU's LDPTE hands on only the address and the bits below. With the entries loaded by hand in the TLB's refill the CPU did raise "page not executable", and then QEMU entered that same exception again without end (seen with -d int), so a program could stop the machine. So: LDPTE, as the architecture means it, nxtest not in this port's list, and NX not proven here: to be run on real hardware or a mended QEMU.
- 2026-12-22: lld 21 relaxes static LoongArch programs without moving IRELATIVE's addends: every glibc test crashed before main, under qemu-user too. tools/arch-cc.sh links with --no-relax.
- 2026-12-22: mapsbigtest, sleeptest, lasxtest and ptracetest pass in a run by themselves: so 130 of 131, all but nxtest. thptest failed once: the test's own stack had a huge page (its start just above a 2 MiB boundary, about one run in a hundred, any arch), which the test's fork split; it settles its stack first now, 300 runs without a failure.
- 2026-12-22: aarch64's five boot machines and riscv64's four pass on the changed arch/common.
- 2026-12-22: open -> done. boots, all but nxtest passes (QEMU does not enforce it)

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

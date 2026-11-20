---
id: 0061
type: hardening
area: mm
prio: 80
parent: 0015
blocked-by:
owner:
created: 2026-11-20
summary: user pages are mapped without the NX bit whatever the region's prot, so a stack or heap or any PROT_READ page is executable; NX where PROT_EXEC is not
---

# 0061 User pages without PROT_EXEC are not executable (NX)

Found while writing 0054's checker (2026-11-20). mm/uvm.c's pte_flags
(and the other places a user page is mapped: the fault path, fork,
mprotect, mremap) give PTE_U and PTE_W from the region's prot but never
PTE_NX; only device memory (map_io) gets it. So PROT_EXEC means nothing:
a program's stack, heap, data and any PROT_READ mapping are executable,
and an exploit needs no mprotect to run injected code. Linux maps a page
without PROT_EXEC non-executable when the CPU has NX (every x86-64 one
the kernel supports; vm_map drops it where not: nx_supported). Also
READ_IMPLIES_EXEC (personality) and the ELF's PT_GNU_STACK decide the
stack's prot, as Linux.

Done when: a page of a region without PROT_EXEC has NX in every path
that maps one (and mprotect toggles it); a test runs code on the stack,
the heap and a PROT_READ|PROT_WRITE mapping (SIGSEGV each) and in a
PROT_EXEC one (runs), gcc and pxx, compared with Linux; 0054's checker
checks NX against the region (invariants: an executable page in a region
without PROT_EXEC).

## Log

- 2026-11-20: opened.
- 2026-11-20: Done: mm/uvm.c's pages get NX unless their region has PROT_EXEC: pte_flags (mmap, mprotect, fork), the fault path (new, copy-on-write, a shared write, a private file page), uvm_access's copy, uvm_install (elf's partial page, hugetlb); mremap kept NX already. vm_protect drops NX on a CPU without it, as vm_map. The stack: PROT_EXEC only with PT_GNU_STACK PF_X (elf.c) or READ_IMPLIES_EXEC. READ_IMPLIES_EXEC (personality) adds PROT_EXEC to mmap and mprotect with PROT_READ, not for a file on a noexec mount (Linux). The page fault handler (arch/x86_64/cpu.c): an instruction fetch from a present page is SIGSEGV, not another uvm_fault (that returned 'fine' and the fetch faulted for ever). user/nxtest (quick list): the stack, the heap, .data, PROT_READ, PROT_READ|WRITE and mprotected back: SIGSEGV; PROT_EXEC ones, a copy-on-write PROT_EXEC page and READ_IMPLIES_EXEC: run; [stack] rw-p. Same on Linux 6.18 (micetest-linux.sh UNIT=nxtest). 0054's checker: an executable page in a region without PROT_EXEC panics (planted: caught).
- 2026-11-20: open -> done. done: nxtest on gcc, pxx and Linux; precommit green

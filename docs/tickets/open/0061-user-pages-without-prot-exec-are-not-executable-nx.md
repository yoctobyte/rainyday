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

---
id: 0005
type: feature
area: mm
prio: 50
parent:
blocked-by:
owner:
created: 2026-11-14
summary: Memory management as two units with a thin common interface: with an MMU and without one.
---

# 0005 Memory management as two units

State: in progress (`mm/nommu.c` is there and boots on the ESP32-S3; programs come with 0014)

Split `mm/` into what both share (the page allocator, kmalloc) and two
alternative units with one interface: `mm/mmu` (today's paging, uvm,
copy-on-write, mmap) and `mm/nommu` (flat memory, `vfork`-style
processes, mmap of anonymous memory and files without protection).
`nommu` only needs to compile at first (0004).

Done when: the `pc` profile uses `mm/mmu` with no change in behaviour;
`mm/nommu` compiles in `micro`.

## Progress

- Part 1 (898c79a): nothing outside `mm/` and `arch/` touches page
  tables. What the kernel needed from them is `uvm_*` (`uvm_lookup`,
  `uvm_resident`, `uvm_discard`, `uvm_install`, `uvm_move_pages`, the
  address-space calls). The page-table API (`vm_*`, `PTE_*`) is
  `mm/vm.h`, private to the MMU unit and the arch. kmalloc's large blocks
  come from `kpages_alloc` (`mm/vmalloc.c`).
- Part 2: the region list (`struct vma`: find, add, remove, split,
  protect, the user-pointer checks) is `mm/vma.c`, shared by both units;
  `uvm_remove` and `uvm_protect` keep the regions and ask the unit to drop
  or reprotect the pages (`uvm_discard`, `uvm_protect_pages`). The MMU
  unit (`mm/uvm.c`) keeps faults, copy-on-write, fork's copy, `uvm_access`.

What `mm/nommu.c` must provide is now exactly the MMU unit's list:
`uvm_fault`, `uvm_access`, `uvm_copy`, `uvm_protect_pages`, the
address-space calls and the page calls above, plus `kpages_*` (contiguous
frames instead of the vmalloc area). It is written with the first no-MMU
arch, where it can run; untested kernel code is not added ahead of it.

## Part 3 (2026-11-17, with 0014)

`CONFIG_MMU` is a unit: `mm/uvm.c`, `mm/vmalloc.c` and the ELF loader
(`elf.c`) with it, `mm/nommu.c` without. Without an MMU every address is a
bus address: `uvm_access` copies within the target's regions, nothing
faults, fork's copy and device mappings are refused (vfork and
`CLONE_VM` are what work), the kernel's large blocks are contiguous
frames. Programs are loaded by the arch's loader (0014, stage 3);
`elf_exec` answers `ENOEXEC` until then.

## Log

- 2026-11-18: moved into the ticket folders (status was the State line above).
- 2026-11-26: done: pc uses the MMU unit (mm/uvm.c, vmalloc, elf) unchanged; mm/nommu.c is the unit without, in the esp32s3 profile (the no-MMU profile the ticket's micro became), which builds today (gcc, 2026-11-26) and boots on the S3.
- 2026-11-26: open -> done.

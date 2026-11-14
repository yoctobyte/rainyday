# 0005 Memory management as two units

State: in progress (the MMU side split out; mm/nommu comes with the first no-MMU arch)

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

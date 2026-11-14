# 0005 Memory management as two units

State: open

Split `mm/` into what both share (the page allocator, kmalloc) and two
alternative units with one interface: `mm/mmu` (today's paging, uvm,
copy-on-write, mmap) and `mm/nommu` (flat memory, `vfork`-style
processes, mmap of anonymous memory and files without protection).
`nommu` only needs to compile at first (0004).

Done when: the `pc` profile uses `mm/mmu` with no change in behaviour;
`mm/nommu` compiles in `micro`.

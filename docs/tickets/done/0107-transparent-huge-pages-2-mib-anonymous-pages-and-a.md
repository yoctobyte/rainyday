---
id: 0107
type: feature
area: mm
prio: 30
parent: 
blocked-by:
owner:
created: 2026-12-10
summary: Linux's 3x faster page faults on the NUC are THP (one fault maps 2 MiB) and the zero page; Rainyday's own 4 KiB fault is already faster than Linux's 4 KiB one
---

# 0107 Transparent huge pages (2 MiB anonymous pages) and a shared zero page for read faults

Measured on the NUC (0081, 2026-12-10), a static program that mmaps 256 MiB,
writes a byte per page, then munmaps it:

| per page | Rainyday 94d70ec | Alpine, THP never | Alpine, THP always (default) |
|---|---|---|---|
| write fault | 1215 ns | 1438 ns | 464 ns |
| munmap | 152 ns | 201 ns | 15 ns |
| read fault | 1208 ns | 780 ns (zero page) | 9 ns |

Probes in the fault path (a throwaway build): ~600 ns inside trap(), of
which zeroing the page ~310 ns; the rest is the exception's entry and
exit. Nothing there to win by much: the gap is huge pages, and Linux
mapping its shared zero page on a read fault instead of allocating.
Large pages also cut TLB misses (pointer chase over 256 MiB: 92 vs 86 ns).

Work: anonymous private regions get a 2 MiB page on a fault when the
aligned 2 MiB around the address lies in the region and a contiguous,
aligned 2 MiB is free (frames_alloc_contig is a slow search now: a buddy
or a free list of 2 MiB blocks needed); split back to 4 KiB pages on a
partial munmap/mprotect/madvise(DONTNEED), on copy-on-write after fork
(or copy the whole 2 MiB), mremap; /proc/PID/smaps AnonHugePages;
madvise(MADV_HUGEPAGE/NOHUGEPAGE), prctl THP_DISABLE;
/sys/kernel/mm/transparent_hugepage/enabled (always, madvise, never).
The zero page: a read fault on anonymous private memory maps one shared,
read-only zeroed frame; the first write copies (a fresh zeroed frame).
Check against mm/invariants.c and the 0053 gate model (frame counts).

Done when: faultbench (above) within ~20% of Alpine's THP numbers on the
NUC; the mm tests (memtest, madvtest, maptest, vmatest, mprottest,
mmaptest, bigmemtest, pagemaptest, dmaforktest, numatest) pass; no 2 MiB
page reaches a gated device's DMA unless the IOMMU maps it as such.

## Log

- 2026-12-10: opened.
- 2026-12-11: The zero page: a read fault on private anonymous memory maps one shared zeroed frame, read-only (mm/uvm.c zero_page, made on first use and kept: the kernel's own reference means shared_frame() always copies it on a write, and it is never freed). The first write is the copy-on-write path, without the copy (frame_alloc's frames are zeroed). Not for shared regions (written in place) nor files' pages. Paths that write into a user page without a write fault, checked: elf.c's copy_out wrote through P2V after a read fault for read-only segments, so it now goes through uvm_access with force (a debugger's write: a shared frame is copied first); mprotect to writable copies shared frames already; vfio and dribuf pins fault with write intent on writable private memory (a read-only pin lets the device read zeros); fork just adds a reference; refs are 32-bit and saturating. QEMU -smp 2: memtest madvtest maptest (with invariants=1) vmatest mprottest mmaptest bigmemtest pagemaptest dmaforktest numatest ptracetest spawntest aslrtest vdsotest systest pass; gcc and pxx build. NUC faultbench: next. Huge pages: not started.
- 2026-12-12: Huge pages (70bd342, 2631cca, 9416009). pmm keeps whole free 2 MiB blocks in a pool (frame_alloc_huge; a two-order buddy). A huge PDE holds each of its 512 frames' references, so counts, COW and pins stay per 4 KiB; any 4 KiB change (vm_map/vm_unmap/vm_protect) splits it, from a reserve of table frames; reads see through it. Write fault → a huge page where the aligned 2 MiB is in the region and unmapped; read fault → the huge zero page (one kept 2 MiB block, read-only; its first write makes a huge page); munmap of a whole huge page frees the block to the pool after the range's one shootdown, unsplit. MADV_HUGEPAGE/NOHUGEPAGE, PR_SET_THP_DISABLE, /sys/kernel/mm/transparent_hugepage/{enabled,defrag,hpage_pmd_size}, AnonHugePages in meminfo. DMA: vfio's map pins and maps per 4 KiB via uvm_lookup, so no 2 MiB IOMMU entry is ever made. user/thptest (quick units) clean under invariants=1; 23 mm units pass (the ten above plus zeropagetest, cowwritetest, mincoretest, ptracetest, oomtest, vfiotest, threads, futextest, spawntest, efaulttest, sealtest, shmsharetest); pxx builds. NUC, thptest per 4 KiB page, 256 MiB, three runs each:
  - Alpine 6.18 THP: write fault 451 ns, munmap 15 ns, read fault 7 ns
  - Rainyday 9416009: write fault 398 ns, munmap 3 ns, read fault 7 ns (4 KiB pages: 1130 / 170 / 840)
  Done-when met. Left, optional: fork keeps huge pages (it splits them now); mprotect of whole huge pages without splitting; khugepaged-style collapse; smaps AnonHugePages per mapping.

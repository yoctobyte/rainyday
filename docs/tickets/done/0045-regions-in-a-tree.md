---
id: 0045
type: hardening
area: mm
prio: 45
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: a process's regions are a linked list walked under the big lock: 65,000 of them make each mm call slow for every CPU
---

# 0045 Regions in a tree

A process's regions (`struct vma`) are a singly linked list. uvm_find,
uvm_new's gap search, mprotect/munmap splits and map_full (ticket 0018)
all walk it, under the big kernel lock. Up to MAX_MAP_COUNT (65530)
regions are allowed, as on Linux, so one process can make every one of its
mm calls cost tens of thousands of steps while the other CPUs wait for
the lock. Found running `reftest limit` (0018): splitting one region page
by page to the limit takes about 16 minutes here, about a second on Linux.

Not a hole (nothing is corrupted), but a cheap way for any user to slow
the whole machine, and real programs (browsers, JVMs, sanitizers) have
thousands of regions.

Fix: an ordered tree (a red-black tree, or a skip list) keyed by start,
with the list kept for in-order walks if that is simpler; a region count
in struct mm so map_full is O(1).

Done when: `reftest limit` finishes in seconds on both kernels, and the
quick list runs it.

## Log

- 2026-11-18: opened.
- 2026-11-20: Done: the regions are also in an AVL tree by start (mm/vma.c; the list stays, in no order, for the code that walks it, with back links so unlinking is O(1)); struct mm counts them (map_full O(1)). uvm_find, lowest_overlap (now also uvm_overlap: brk's check), uvm_merge's neighbours, uvm_remove (from the lowest region meeting the range on), uvm_protect, uvm_sealed go down the tree. The empty heap is kept out of the tree (it may lie inside another mapping); brk and mremap's grow-in-place say when a region's end changed (uvm_resized); a region whose start moves is taken out and put back; fork's copy indexes its new list (uvm_index). vma.check=1: after each change list and tree are checked against each other (count, marks, order, no overlap, heights, balance) and a disagreement panics. Found by the new user/vmatest (20,000 random mmap/munmap/mprotect/mremap/brk/fork steps against a model, checked with mincore and /proc/self/maps; Linux passes): mprotect and a moving mremap did not join a region with like neighbours as Linux does, so a region split and protected back stayed in pieces and a later mremap of it was EFAULT; both join now (uvm_protect repeats the merge until nothing joins). reftest runs the map limit by default now (65,530 splits): 0.1 s gcc, 0.4 s pxx; the kernel before: 113 s (fails the test's 30 s bound). vmatest and reftest in the quick list; vmatest ok with vma.check=1.
- 2026-11-20: open -> done. tree, vmatest, reftest limit in the quick list
- 2026-11-20: ultrareview 1 (a62bde0~1..47fdc22): the heap's region was freed when munmap or a MAP_FIXED mmap covered it whole, and brk then used the freed block (and since 0045 linked it into the tree): an unprivileged use after free, pre-existing. Now the heap stays as an empty region. vmatest checks both ways (crashed on the old kernel). Also from the review: range_free and MAP_FIXED_NOREPLACE through uvm_overlap; uvm_unmapped walks the tree down (no list copy, no sort).

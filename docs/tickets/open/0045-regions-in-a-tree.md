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

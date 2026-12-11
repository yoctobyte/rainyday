---
id: 0110
type: bug
area: mm
prio: 50
parent: 
blocked-by:
owner:
created: 2026-12-11
summary: a page fault that finds no free frame (uvm_fault: frame_alloc 0) returns -1 and the process gets SIGSEGV, as if its access were bad; Linux reclaims, then OOM-kills.
---

# 0110 Out of memory at a page fault is a SIGSEGV: no reclaim, no OOM policy

Reported by rainyday-userspace (12-11, 0104): in a 512 MiB VM, a Windows
program running wined3d plus Mesa softpipe died with SIGSEGV writing to
memory NOT had reserved (mmap MAP_NORESERVE, then mprotect). With 2 GiB
it runs. Not proven to be out of memory, but uvm_fault (kernel/mm/uvm.c)
answers a failed frame_alloc with -1, and the trap path turns that into
SIGSEGV: a program that did nothing wrong looks as if it had crashed on
a bad pointer, and its crash report blames its own code.

What Linux does: reclaim first (the page cache, other clean pages), then
the OOM killer picks a victim (by its badness: size, oom_score_adj) and
kills it with SIGKILL, and the fault is retried. With overcommit off
(vm.overcommit_memory=2) the mmap/mprotect fails up front instead.

To do:
1. Measure first: reproduce (a program that touches more anonymous
   memory than the VM has) and log when it happens (free frames, the
   page cache's size).
2. Reclaim: whatever clean memory the kernel can give back (the page
   cache's clean pages, freed kmalloc slabs) before giving up.
3. Then an OOM policy: kill the largest process (oom_score_adj
   respected, init and the kernel's own never), say so in the log
   (as Linux's "Out of memory: Killed process"), retry the fault.
4. Optionally commit accounting (overcommit_memory 2) so a program can
   be refused at mmap time; Linux's default (heuristic overcommit) is
   the model.

Done when: a program that runs the machine out of memory is killed with
SIGKILL and a log line, or gets ENOMEM where Linux would; never a
SIGSEGV for a valid access; a unit test that exhausts a small VM's memory
checks it.

## Log

- 2026-12-11: opened.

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
- 2026-12-12: steps 1 and 3 done. uvm_fault answers -ENOMEM (not -1) when a frame or page table cannot be had; the page-fault trap then calls mm/oom.c: the process with the most resident memory (weighed by oom_score_adj; -1000, init and memory-less kernel processes never) gets SIGKILL and "rainyday: out of memory: killed process N (name), K kB resident, oom_score_adj A; F kB free"; the fault goes again once it is gone (nobody else chosen while it dies, up to 5 s). The victim itself dies on its way out; the kernel's own copy for it gets -EFAULT so its call ends. user/oomtest (in the quick units): a hog in the 1 GiB units VM takes 966 of 968 MiB free and dies of SIGKILL, the memory comes back, an oom_score_adj 1000 process is chosen before a bigger 0 one. Memory units (memtest, cowwrite, zeropage, madv, mmap, mprot, efault, ptrace, futex, threads, sig...) 16/16 ok. Left: step 2, reclaim before killing (ext2/fuse page-cache pages only the cache holds: needs a clean/dirty mark first); step 4 overcommit accounting; other uvm_fault callers (futex, madvise, vfio, dribuf) still treat -ENOMEM as EFAULT.
- 2026-12-12: step 2 done: before choosing a process, mm/oom.c asks ext2 for clean cached pages (ext2_reclaim, 1 MiB at a time): pages only the cache holds (no mapping) of files whose lock is free; clean because writes go to the disk and the page together and shared writable mappings are written back when they go. /proc/meminfo's Cached is ext2's page cache now (was 0). oomtest DIR (tools/disktest.sh UNITS=, ext2): a 16 MiB file's pages cached, Cached 16384 kB -> 0 kB before the kill, the hog got 14 MiB more than was free, the file reads the same after; e2fsck -fn clean. fuse's cache is left alone (its writeback skips the server's own). Left: step 4 (overcommit accounting), optional; vfio/dribuf faults still EFAULT on no memory.
- 2026-12-12: open -> done. done-when met (12-12): out of memory at a fault reclaims ext2's clean cache, then kills by RSS/oom_score_adj with SIGKILL and a log line; never SIGSEGV; oomtest in the quick units and with a disk. Not done, optional, open a ticket when one matters: overcommit accounting (vm.overcommit_memory 2), vfio/dribuf mapping faults still EFAULT when out of memory, fuse's page cache not reclaimed.

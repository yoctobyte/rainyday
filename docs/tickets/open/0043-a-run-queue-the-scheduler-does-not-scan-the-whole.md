---
id: 0043
type: feature
area: proc
prio: 60
parent: 
blocked-by:
owner:
created: 2026-11-18
summary: The scheduler scans every process-table slot twice per pick, under the big lock; with 512 slots that grows 4x. Run queues (per CPU, or one) make a pick cost what is runnable, not the table.
---

# 0043 A run queue: the scheduler does not scan the whole table

`kernel/proc.c` (the scheduler loop, ~line 280) walks `procs[0..NPROC)`
twice for each choice (real-time first, then round robin), and
`proc_alloc`, `proc_find`, signals to groups and many `/proc` paths scan
it too. With 0040 the table went from 128 to 512 slots (an XFCE desktop
peaks near 120 threads), so each pick reads four times as many slots,
all under the big lock that pixx already names as the desktop's main
cost.

Fix: runnable threads on a queue (per CPU later, with the lock split);
pids found through a hash or the pid namespace records (`ns.c` has
`recs[4 * NPROC]`); the table itself allocated (or grown) rather than
a fixed array, which also frees the micro profile's SRAM.

Measure before and after: the XFCE desktop's start in QEMU (pixx-cc
times it), and a fork/exit and a pipe ping-pong benchmark.

Done when: a pick costs O(runnable), the measurements above are in this log, and NPROC can be 4096 for pc with no slower desktop start; gcc and pxx.

## Log

- 2026-11-18: opened.

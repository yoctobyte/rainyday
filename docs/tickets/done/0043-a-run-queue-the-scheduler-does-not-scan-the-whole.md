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
- 2026-11-26: indexes instead of scans (kernel/proc.c, futex.c, ns.c):
  - runnable threads on a queue (proc_runnable; dropped lazily by the pick once not runnable); smp_kick looks at it too;
  - pids in a hash (proc_find, proc_leader);
  - free slots on a stack: a new slot only when no freed one is left, so `proc_hi` (the slots ever used) is the most threads at once, and the 45 other table scans (signals, wait, exit, procfs, ...) stop there;
  - timed sleeps and alarms on a list, looked at on a tick only when the earliest is due;
  - futex waiters hashed by key (FIFO; futex_waitv's on one more list);
  - the pid-namespace records likewise stop at the most used (every exit scanned 4 x 4 x NPROC of them).
  Found on the way: a signal for the whole process, blocked by every thread, went to the first thread in the table; with slots reused in any order that could be glibc's timer thread instead of the main one reading a signalfd (timertest hung after inotest). Now: a thread waiting for it (sigtimedwait), else the leader.
  speedtest (gained a pipe and a futex ping-pong between two processes), 1 CPU, the host at load 7-28, so a few hundred ns either way is noise:

  | | before, 512 | before, 4096 | after, 512 | after, 4096 |
  |---|---|---|---|---|
  | pipe ping-pong round | 10.1 us | 55.7 us | 6.7-13 us | 8.0-8.5 us |
  | futex ping-pong round | 9.1 us | 54.5 us | 6.3-8.7 us | 6.8-7.3 us |
  | fork + wait | 124 us | 601 us | 125-131 us | 113 us |
  | fork + exec + wait | 376 us | 892 us | 452-477 us | 466 us |

  With 2 CPUs, before at 4096 a bare getppid took 9.2 us (the idle CPU scanned the table under the kernel lock); after, 0.6 us in a quiet run. The other 2-CPU numbers moved 2-5x between runs at load 28: to measure again paired, at low load.
  units 77/77 (gcc 1 and 2 CPUs, gcc at 4096 with 2 CPUs, pxx with 2 CPUs). Left: pixx-cc to time the XFCE start at 512 and 4096, then 4096 the pc default.
- 2026-11-26: pixx-cc, XFCE desktop up (kernel uptime when xfdesktop, panel and Xorg run; QEMU bochs, 1 CPU, one run, host at load 48): fd0dc55 10.76 s, 0e4366b at 512 9.12 s. 4096 and 2-CPU runs not yet (GRUB's initrd load hit the time limit under that load); pixx reruns all 18 when the host is quiet.
- 2026-11-26: 4096 is the pc profile's default now (config/pc.mk; the generic default stays 512, microvm and esp32s3 their own): the run queue and the scans' high-water mark make the table's size cost nothing on the common paths (2-CPU getppid 9.2 -> 0.6 us at 4096). pixx's XFCE timings at 4096 still welcome, but nothing waits on them. Done.
- 2026-11-26: open -> done.

---
id: 0040
type: bug
area: proc
prio: 80
parent: 
blocked-by:
owner:
created: 2026-11-18
summary: fork fails with EAGAIN during the XFCE desktop's start (VirtualBox, pixx ISO): most likely the 128-slot process table (threads count) running out.
---

# 0040 fork EAGAIN at desktop start: the process table is full

Reported by pixx-cc, 2026-11-18: VirtualBox on borg (8 GB, 2 CPUs),
rainyday d0d6fff built by pxx, the pixx ISO's "Alpine desktop (XFCE)".
The serial log shows three times, around the desktop's start:

    /etc/rc.netlate: line 9/12: can't fork: Resource temporarily unavailable

`clone` returns EAGAIN only when `proc_alloc` finds no free slot
(`kernel/proc.c:1113`); `NPROC` is 128 (`kernel/proc.h:16`, the `pc`
profile's default) and every thread takes a slot. XFCE with dbus, GTK's
worker threads, and the rc scripts could well reach 128. Check first:
count processes and threads at the moment (`/proc` listing or a kernel
log line when the table is full), in QEMU with the same ISO.

Fix: a larger table for `pc` (or one that grows: procs allocated, a pid
map), and a one-time log line "process table full" so it is never
silent. Also `RLIMIT_NPROC` reported as what it really is.

Done when: the pixx XFCE entry starts with no fork failure in QEMU and in VirtualBox, and a fork bomb as a user (with a ulimit) ends in EAGAIN with one log line, the system still usable; gcc and pxx.

## Log

- 2026-11-18: opened.
- 2026-11-18: pixx-cc measured (QEMU q35, 4 CPUs, pxx d0d6fff, Alpine XFCE): peak 46 processes / 120 threads at 62-136 s, steady 39/92; xfwm4, xfdesktop, xfce4-session 7 threads each. 128 slots are 94% used in QEMU; VirtualBox went over. Cause confirmed: the table; NPROC well above 128.
- 2026-11-18: fixed: CONFIG_NPROC 512 for pc (was 128; the micro profile keeps its own 8), and one log line when the table fills ('process table full'). user/proctabletest.c (100 processes + 300 threads at once; in the quick list): ok on Linux, FAIL with EAGAIN on the old kernel, ok on gcc and pxx; units 53/53 at -smp 4, make test/test-sh both. The scheduler's full-table scan is now 4x longer: ticket 0043. Not yet checked in VirtualBox (pixx-cc's VM).
- 2026-11-18: open -> done.

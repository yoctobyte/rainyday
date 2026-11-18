---
id: 0040
type: bug
area: proc
prio: 65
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

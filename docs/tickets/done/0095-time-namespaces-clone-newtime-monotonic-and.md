---
id: 0095
type: feature
area: proc
prio: 30
parent: 
blocked-by:
owner:
created: 2026-12-10
summary: unshare(CLONE_NEWTIME) fails although /proc/self/ns/time is listed; time namespaces with CLOCK_MONOTONIC/BOOTTIME offsets (/proc/self/timens_offsets) applied everywhere a clock is read or a deadline set
---

# 0095 Time namespaces (CLONE_NEWTIME): monotonic and boottime offsets

Rainyday lists /proc/PID/ns/time{,_for_children} (the initial namespace,
ns.c) but has no time namespaces: unshare(CLONE_NEWTIME) fails with an
error other than EPERM. Programs that test for them by the file's presence
(Linux's ntsync selftest wait_any_monotonic_timens; CRIU; container
runtimes; maybe systemd-nspawn) then fail instead of skipping.

Linux's shape: a namespace holds offsets for CLOCK_MONOTONIC and
CLOCK_BOOTTIME, written to /proc/self/timens_offsets before the first
process enters it (the unsharer's children do: time_for_children). The
offsets are applied where user space sees those clocks: clock_gettime and
the vDSO (Linux gives such processes a vvar page of their own),
clock_nanosleep/timer_settime/timerfd absolute times, futex and ntsync
absolute deadlines (converted to the host's clock), /proc/uptime.

Meanwhile user/ntsynctest leaves out the one ntsync test that needs them
and says so. Alternative if not wanted: stop listing ns/time, as Linux
without CONFIG_TIME_NS does.

Done when: unshare(CLONE_NEWTIME) plus timens_offsets works for children; clock_gettime (vDSO too), clock_nanosleep TIMER_ABSTIME and ntsync deadlines honour the offset; ntsynctest runs wait_any_monotonic_timens and passes.

## Log

- 2026-12-10: opened.
- 2026-12-10: Done. Time namespaces: ns.c holds the MONOTONIC and BOOTTIME offsets. unshare(CLONE_NEWTIME) sets the namespace for children; the caller stays where it is, as with pid namespaces. clone with CLONE_NEWTIME, setns on a namespace file or a pidfd, and /proc/PID/ns/time_for_children all follow that. /proc/PID/timens_offsets is writable until a process enters (EACCES after that; the first namespace's are fixed), needs CAP_SYS_TIME, and refuses an offset that would put the clock below 0 (ERANGE). Rainyday has no vDSO, so now() (syscall.c) adds the offsets to every clock read; clock_read is the namespace's view, so absolute nanosleep, futex and ntsync deadlines agree with it. Absolute ptimers and timerfds go back to host time (timens_apply -1). /proc/uptime shows the boot-time offset. user/timenstest checks all of it. ntsynctest now runs wait_any_monotonic_timens and passes 13/13 (it waits until the VM's clock reaches 12 s, because Linux and Rainyday refuse a -10 s offset before that). gcc and pxx kernels; nstest, pidnstest, timertest, futextest, cputimetest and timextest still pass.
- 2026-12-10: open -> done.

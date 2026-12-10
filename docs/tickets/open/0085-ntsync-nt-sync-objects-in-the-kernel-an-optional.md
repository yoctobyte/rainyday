---
id: 0085
type: feature
area: proc
prio: 70
parent:
blocked-by: 0084
owner:
created: 2026-12-06
summary: NT's waitable objects (events, mutants, semaphores, wait-for-multiple) in the kernel, Linux's /dev/ntsync interface, as an optional build unit (CONFIG_NTSYNC); only if NOT's userland waits prove too slow. Off by default; never in esp32s3 or microvm.
---

# 0085 ntsync: NT sync objects in the kernel, an optional build unit

Related: 0084 (NOT), 0083 (RULSW).

NOT keeps NT's waitable objects in userland (not/nt_sync.c): a wait is
an NT call NOT holds unanswered until its object is signaled. That is
the default and stays so: Rainyday is a Unix kernel first (the owner,
2026-12-06). This ticket is the possible later step, if programs that
wait a lot prove slow (each wait and each signal is a round trip
through NOT):

- A kernel unit, `CONFIG_NTSYNC` in `kernel/config/*.mk` (as
  `CONFIG_RULSW`), built through `$(call unit,NTSYNC,ntsync.c)`; off by
  default, never in esp32s3 or microvm (no NT there at all).
- Linux's interface, not our own: `/dev/ntsync` with its ioctls
  (NTSYNC_IOC_CREATE_SEM, _CREATE_MUTEX, _CREATE_EVENT, _WAIT_ANY,
  _WAIT_ALL, the per-object release/set/reset/pulse/read/kill; merged in
  Linux 6.14, Documentation/userspace-api/ntsync.rst). Wine already uses
  it, so Wine on Rainyday gets it unchanged.
- NOT then hands its objects' waits to it when the device is there, and
  keeps its own waits when not (the same programs, either way).

Not in it: anything else of NT (handles, names, the registry): those
stay in NOT.

Done when: the unit builds and is off by default; Linux's ntsync
selftests (tools/testing/selftests/drivers/ntsync) pass on it; NOT uses
it when present and rulswtest passes both with and without it; a
measurement shows the gain (a wait-heavy program, with and without). 

## Log

- 2026-12-06: opened.
- 2026-12-10: Owner 2026-12-10: postponed. NOT's waits in userland are fine as long as they work; taken up only if they prove a performance problem.
- 2026-12-10: Kernel unit done. kernel/ntsync.c implements Linux's /dev/ntsync ioctl for ioctl (semaphores, mutexes, events, wait-any/all up to 64, alert, owner-dead, realtime/monotonic deadlines). Under the one kernel lock, so no per-object locks: each object keeps FIFO lists of any- and all-waiters, and a waiter takes what it gets in the same step as it is woken. CONFIG_NTSYNC ?= n in pc.mk; build it with make CONFIG_NTSYNC=y (BUILD=build/gcc-ntsync keeps it apart). The Makefile now rewrites config.h whenever its content changes, so a command-line CONFIG_X counts. fs/sysfs.c's two CONFIG_INPUT #ifdefs are marked unit-ifdef-ok, and check-units passes again. Linux's selftest (user/ntsync-selftest, unmodified, torvalds 15e8f9651c20) runs via user/ntsynctest: 12/12 on the gcc and pxx kernels. wait_any_monotonic_timens is left out because Rainyday has no time namespaces: ticket 0095. NOT's side (use /dev/ntsync when present, measure) is with the rainyday-userspace session.

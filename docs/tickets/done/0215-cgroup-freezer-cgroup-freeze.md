---
id: 0215
type: feature
area: proc
prio: 40
parent: 0070
blocked-by:
owner:
created: 2026-12-25
summary: the cgroup v2 freezer: cgroup.freeze stops a cgroup's threads (docker pause, systemctl freeze), cgroup.events' frozen
---

# 0215 cgroup freezer: cgroup.freeze

docker pause, podman pause, systemctl freeze and systemd-oomd's tooling write cgroup.freeze;
cgroup.events said "frozen 0" whatever happened.

As Linux's v2 freezer: writing 1 marks every thread in the subtree (freeze_kick). The mark
counts as a pending signal, so an interruptible sleep ends. A thread running in user mode
gets its CPU's need_resched. On its way to user mode a marked thread re-arms an interrupted
call (as PTRACE_INTERRUPT does) and sleeps killably until the subtree thaws: only SIGKILL
gets through, other signals wait. Nothing is told to the parent (no SIGCHLD, no WUNTRACED
status). cgroup.events' frozen is 1, with a modify event, once every thread there has
stopped (an empty cgroup at once). A process moved into a frozen cgroup stops, one moved
out goes on. Kernel threads stay in the root and are never frozen.

Done when: a frozen cgroup's threads stop and come back as they were.

## Log

- 2026-12-25: opened.
- 2026-12-25: done: cgroup.c (freeze_set, freeze_kick, cgroup_freeze_wait at user return, frozen_tell), signal_pending's freeze_kick. freezetest: a busy child stops counting, frozen 1, no stop told to waitpid, a SIGUSR1 waits for the thaw; g/h frozen with g; moved out it counts and takes the signal, moved in it stops; thawed it counts; SIGKILL kills it frozen; a blocked read frozen, written to meanwhile, and after the thaw its read ran again and got the data (no EINTR). gcc at 1 and 2 CPUs, pxx; ptracetest, pollwaketest, futexstress, signal tests, cgrouptest ok; systemdtest PASS; i686, aarch64 build; check-units ok.
- 2026-12-25: open -> done. cgroup.freeze works

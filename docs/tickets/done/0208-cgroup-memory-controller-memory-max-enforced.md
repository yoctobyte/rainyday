---
id: 0208
type: feature
area: proc
prio: 55
parent: 
blocked-by:
owner:
created: 2026-12-24
summary: Docker --memory and systemd MemoryMax= do nothing: pids is the only cgroup controller
---

# 0208 cgroup memory controller: memory.max enforced, memory.current, memory.events

Our cgroups have one controller, pids. Docker drops `--memory` with a
warning, containerd logs an error for each container (it watches
`memory.events` for OOM kills), and systemd's MemoryMax= does nothing.

Needed: pages charged to a cgroup when they become a process's (anonymous
memory, tmpfs, page cache at least counted), `memory.current`, `.peak`,
`.max` (at the limit: reclaim, then the OOM killer among the cgroup's
own), `.events`, `.stat` in part, `memory.oom.group`. Offered in
`cgroup.controllers` only once it is enforced ("what is taken is enforced").

Done when: a test shows a process past its cgroup's `memory.max` killed,
others untouched, `oom_kill` counted in `memory.events`; and
`docker run --memory 32m` holds.

## Log

- 2026-12-24: opened.
- 2026-12-24: done: kernel/memcg.c (CONFIG_MEMCG, every config with cgroups in use): anon, page cache and tmpfs pages counted per frame; memory.max, current, peak, events, stat, oom.group; at the limit the cgroup's own clean cache goes first, then the OOM killer among its processes; pages left at rmdir go to the parent. memcgtest; docker --memory in tools/dockercheck-guest.sh (OOMKilled told). Not there: memory.high, low, min, reclaim, kernel memory; no swap
- 2026-12-24: open -> done. memcgtest, docker run --memory

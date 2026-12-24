---
id: 0203
type: feature
area: proc
prio: 55
parent: 
blocked-by:
owner:
created: 2026-12-24
summary: Docker --memory and systemd MemoryMax= do nothing: pids is the only cgroup controller
---

# 0203 cgroup memory controller: memory.max enforced, memory.current, memory.events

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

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
- 2026-12-24: the rest but swap: memory.high (past it a process gives back that cgroup's clean cache on its way back to user mode; still over, it sleeps as Linux's penalty: the overage squared times the pages since the last wait, none under 10 ms, at most 2 s), memory.low and memory.min (reclaim for a limit above, the machine or memory.reclaim passes cgroups at them by; below low only when that was not enough, memory.events' low; never below min), memory.reclaim (EAGAIN short of it); memory.events counts low and high. Reclaim marks the caller stalled for memory (0211). memcgtest in Alpine on Rainyday (the units' initrd has no mke2fs, so there it skips ext2): under memory.high 4M a 16 MiB mapped read stays at 4096 kB (peak 4100), with memory.low 8M a cgroup keeps its 5120 kB of cache while its sibling reads 24 MiB under their parent's 12M, 0 kB without it. Note: ext2's page cache holds mapped pages only; read(2) goes by the block cache, which no cgroup is charged for.

---
id: 0202
type: feature
area: proc
prio: 50
parent: 
blocked-by:
owner: rainyday-2
created: 2026-12-24
summary: runc (Docker), crun and systemd give a cgroup its device rules as an eBPF program; without bpf(2) no container of theirs starts
---

# 0202 Device programs on cgroups: bpf(2) for BPF_CGROUP_DEVICE

What and why.

Done when: 

## Log

- 2026-12-24: opened.
- 2026-12-24: open -> working. taken by rainyday-2 (branch night); found by Docker on Rainyday (0164)

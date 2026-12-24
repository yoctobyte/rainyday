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

On cgroup v2 there is no devices controller: runc, crun and systemd
(DeviceAllow=) load a small eBPF program and attach it to the cgroup, and
the kernel runs it at every open and mknod of a device. Without bpf(2)
runc gives up, so no Docker container started.

`kernel/bpfdev.c` (CONFIG_BPFDEV) takes programs of type
BPF_PROG_TYPE_CGROUP_DEVICE alone, and of eBPF what those need: loads from
the context, moves, arithmetic, jumps forward only (so each ends), exit.
Anything else is refused at load. bpf(2): PROG_LOAD, PROG_ATTACH,
PROG_DETACH, PROG_QUERY, PROG_GET_NEXT_ID, PROG_GET_FD_BY_ID,
OBJ_GET_INFO_BY_FD. Asked at open, mknod and the mount of a block device,
for the caller's cgroup and those above it: each must agree.

Done when: `user/bpfdevtest.c` passes, and `docker run` works
(`tools/dockercheck-guest.sh`).

## Log

- 2026-12-24: opened.
- 2026-12-24: open -> working. taken by rainyday-2 (branch night); found by Docker on Rainyday (0164)
- 2026-12-24: bpf(2) for device programs (kernel/bpfdev.c, bpfdevtest); Docker 29.9.3 in Alpine: all 35 checks of tools/dockercheck-guest.sh pass
- 2026-12-24: working -> done. Docker runs

---
id: 0206
type: feature
area: proc
prio: 50
parent: 
blocked-by:
owner: rainyday-2
created: 2026-12-24
summary: runc (Docker), crun and systemd give a cgroup its device and address rules as eBPF programs; without bpf(2) no container of theirs starts, and systemd leaves the rules out
---

# 0206 Programs on cgroups: bpf(2) for devices and packets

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

## Packets

systemd (262) asks once whether packet programs (BPF_PROG_TYPE_CGROUP_SKB)
load, and without them leaves every cgroup program out, its device rules
too: `DevicePolicy=closed` did nothing here, and only one line in the
journal said so (about the firewall). So packet programs, with what
systemd's use:

- attached for a cgroup's packets out (no: EPERM to the sender) and in
  (no: dropped before the socket), IPv4 and IPv6, lo too. A socket belongs
  to the cgroup it was made in, an accepted one to its listener's, as on
  Linux; it holds that cgroup, and a cgroup its parent.
- maps: BPF_MAP_TYPE_ARRAY and LPM_TRIE (searched one by one: fine for
  systemd's lists, slow for thousands), 4 MiB each at most; helpers:
  map_lookup_elem, skb_load_bytes; the atomic add.
- of struct __sk_buff: len, mark, protocol, ingress_ifindex, ifindex. A
  program that reads another field loads (Linux would take it), and then
  says no to every packet.

`user/bpfskbtest.c`; with real systemd `tools/systemdlimits-guest.sh`.

Not here: programs with BTF, global data and links (libbpf's skeletons),
so systemd's RestrictNetworkInterfaces= and SocketBindDeny= stay without
effect, as on any kernel without them; systemd does not say so.

## Log

- 2026-12-24: opened.
- 2026-12-24: open -> working. taken by rainyday-2 (branch night); found by Docker on Rainyday (0164)
- 2026-12-24: bpf(2) for device programs (kernel/bpfdev.c, bpfdevtest); Docker 29.9.3 in Alpine: all 35 checks of tools/dockercheck-guest.sh pass
- 2026-12-24: working -> done. Docker runs
- 2026-12-24: 0202 -> 0206 (main took the number); open again: systemd's device rules had no effect, for want of packet programs. Those are in, with maps; bpfskbtest, and under systemd 262 DevicePolicy=, DeviceAllow=, IPAddressAllow=/Deny= and IPAccounting= do what they say
- 2026-12-24: working -> done. with systemd 262 as it says: tools/systemdlimits-guest.sh passes
- 2026-12-25: since these programs a device whose DeviceAllow=char-NAME is not named in /proc/devices is refused (logind's char-drm: GNOME had no GPU; fixed in 2e796674). tools/systemdlimits-guest.sh now checks that every major in /sys/dev is named there, that char-drm is let through, and that another major is refused; the first two fail before that fix.

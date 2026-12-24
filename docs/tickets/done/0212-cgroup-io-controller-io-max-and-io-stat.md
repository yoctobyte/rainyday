---
id: 0212
type: feature
area: proc
prio: 40
parent: 0070
blocked-by:
owner:
created: 2026-12-24
summary: the cgroup io controller: io.max (rbps, wbps, riops, wiops by whole disk) holds a cgroup's transfers to its rates; io.stat counts them; no io.weight
---

# 0212 cgroup io controller: io.max and io.stat

Docker's --device-read-bps/--device-write-iops and systemd's IOReadBandwidthMax= write
io.max; container tools and systemd-cgtop read io.stat. Until now the root offered no io
controller at all.

blk_io() counts every transfer of a whole disk in the cgroups (with io on) of the process
that asks for it. A cgroup with a limit on that disk holds the asker before the transfer,
uninterruptibly, until its budget allows it. The budget is a token bucket: each transfer
moves the time it is spent up to by its bytes (or one operation) at the rate, and starts no
earlier than 100 ms ago, so up to 100 ms of the rate may come at once. The block cache's
writes and read-ahead are counted where they are made, as on Linux without writeback
cgroups.

Not done: io.weight and io.bfq.weight (the files are absent rather than taken and ignored),
io.latency, io.cost, and partitions in io.max (ENODEV, as on Linux).

Done when: io.max holds reads and writes to its rates, io.stat counts them, and systemd
still boots with the controller there.

## Log

- 2026-12-24: opened.
- 2026-12-24: done: kernel/cgroup.c (io_files, io_max, io_show, cgroup_io), blk_io's hook (only while some cgroup has io on). iotest, a loop disk on tmpfs: 4 MiB O_DIRECT read 0.01 s free, 1.90 s under rbps=2097152; 50 4 KiB writes 0.40 s under wiops=100; io.stat 7:0 rbytes=4194304 wios=50; limits lifted it is quick again. gcc and pxx, 2 CPUs; cgrouptest, looptest, blkcachetest, cpumaxtest, memcgtest, psitest ok; systemdtest PASS; i686, aarch64 build; check-units ok.
- 2026-12-24: open -> done. io.max and io.stat work

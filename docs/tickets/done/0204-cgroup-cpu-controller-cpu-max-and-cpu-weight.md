---
id: 0204
type: feature
area: proc
prio: 40
parent: 
blocked-by:
owner:
created: 2026-12-24
summary: cpu.max is done; left: cpu.weight, sharing the CPU between cgroups by weight (docker --cpu-shares, systemd CPUWeight=)
---

# 0204 cgroup cpu controller: cpu.max and cpu.weight

`docker run --cpus 0.5` is refused ("NanoCPUs can not be set"), and
systemd's CPUQuota= and CPUWeight= do nothing.

Needed: `cpu.max` (quota and period: a cgroup's threads wait once it is
used up), `cpu.weight` in the scheduler's pick, `cpu.stat`'s nr_periods,
nr_throttled, throttled_usec. Touches the scheduler, so after 0192's
decisions about it.

Done when: a test shows two busy cgroups share by weight, and one under
`cpu.max` 50000 100000 gets half a CPU.

## Log

- 2026-12-24: opened.
- 2026-12-24: cpu.max done, without touching the scheduler's pick: a thread's time is counted on its way back to user mode, at its exit and when it moves; one whose cgroup (or one above) has used up its quota sleeps there, where it holds nothing, until a period brings new quota; an overrun comes off the next period. cpu.stat: nr_periods, nr_throttled, throttled_usec. Real-time threads are neither counted nor held, as Linux's. cpumaxtest (one busy, two together, a parent's limit, short processes, kill, move): gcc, pxx, clang, 4 CPUs, mips; not run on Linux. docker run --cpus 0.5 works. Left: cpu.weight (docker --cpu-shares and CPUWeight= fail: there is no such file), which needs the pick, so after 0192's scheduler work lands; cpu.max.burst
- 2026-12-24: cpu.weight and cpu.weight.nice done, still outside the scheduler's pick: each cgroup under one with cpu on counts its time, halved every 100 ms; a thread on its way back to user mode (at most once a millisecond) is held for 1 ms while one of its cgroups is ahead of a sibling (more time for its weight, by 2 ms at weight 100) that has a thread waiting for a CPU, so nothing waits where the CPU is not short. Counting only while some cgroup has a cpu.max or a weight not 100. cpuweighttest (on one CPU 100/100 0.50/0.50, 100/300 0.25/0.72, 900/300 0.73/0.27; alone at weight 1 the whole CPU; on two CPUs 1.00 each): gcc at 2 and 4 CPUs, pxx; not run on Linux. Left: cpu.max.burst, cpu.idle.
- 2026-12-24: open -> done. done: cpu.max and cpu.weight both shown by tests
- 2026-12-24: cpu.idle: an idle cgroup is weighed as Linux's (3 of 1024), its cpu.weight aside (systemd's CPUWeight=idle): against weight 100 on one CPU 0.97 to 0.00, alone the whole CPU. cpuweighttest: gcc at 2 and 4 CPUs, pxx. Left: cpu.max.burst.
- 2026-12-24: docker run --cpu-shares 512 works (cpu.weight set, below 100): tools/dockercheck-guest.sh's new cpu-shares line; the whole check, 47 lines, ok on seven.
- 2026-12-24: cpu.max.burst: unused quota carried over, up to the burst (Linux's refill: what a period left plus a quota per idle period, at most the burst); a burst past the quota, or a quota under the burst, refused (EINVAL); cpu.stat's nr_bursts and burst_usec. cpumaxtest: at 20% with a burst of 20 ms after an idle half second, one burst of 20000 us, 0.22 of a CPU; gcc at 2 and 4 CPUs, pxx.

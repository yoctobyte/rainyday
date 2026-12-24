---
id: 0214
type: feature
area: proc
prio: 40
parent: 0070
blocked-by:
owner:
created: 2026-12-25
summary: the cgroup cpuset controller: cpuset.cpus limits where a cgroup's threads run, as Docker's --cpuset-cpus and systemd's AllowedCPUs= set it
---

# 0214 cgroup cpuset controller: cpuset.cpus

Docker's --cpuset-cpus, systemd's AllowedCPUs= and Kubernetes' static CPU manager write
cpuset.cpus. Until now the root offered no cpuset controller.

A cgroup's effective CPUs are those it names that its parent has. When it names none, or
none of them are left, it gets the parent's (cgroup v2's rule). A thread runs on the part
of its sched_setaffinity request that its cgroup has, or on all of its cgroup's CPUs if
that part is empty, as on Linux. A request with none of its cgroup's CPUs is EINVAL. A
running thread leaves a CPU taken from it at that CPU's next tick. The proc keeps
cpus_user (what it asked for) apart from cpus_allowed (what the scheduler uses).

cpuset.mems takes node 0 only (numa.c has the one node). cpuset.cpus.partition stays
"member": no partitions, so no CPU is taken from the others' scheduling. Only the first
64 CPUs count, as with affinity.

Done when: cpuset.cpus holds a cgroup's threads to its CPUs, and moves those already
running.

## Log

- 2026-12-25: opened.
- 2026-12-25: done: cgroup.c (cpuset_files, cpus_eff, cgroup_cpus_apply at attach, fork and setaffinity), proc.h's cpus_user. cpusettest: in a cgroup with cpuset.cpus 1, affinity is CPU 1 and runs there; CPU 0 alone EINVAL; 0-1 gives 1; a child naming 0 under a parent with 1 runs on 1; a busy thread moves off a CPU its cpuset lost within 0.01 s; malformed lists, CPU N, node 1 refused. gcc at 2 and 4 CPUs, pxx at 2; cgrouptest, cpuweighttest, cpumaxtest, smptest, psitest, iotest, memcgtest ok; systemdtest PASS; i686, aarch64 build; check-units ok.
- 2026-12-25: open -> done. cpuset.cpus works

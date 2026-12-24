---
id: 0211
type: feature
area: proc
prio: 40
parent: 
blocked-by:
owner:
created: 2026-12-24
summary: /proc/pressure and cpu/memory/io.pressure, sampled at each tick, with avg10/60/300 as Linux's; a real /proc/loadavg
---

# 0211 Pressure stall information: /proc/pressure and the cgroups' cpu, memory and io.pressure

systemd-oomd decides by memory.pressure, systemd's resource accounting
and monitoring tools (top's load, below, atop, Docker's stats where
asked) read /proc/pressure and /proc/loadavg. Rainyday had no PSI files,
and /proc/loadavg said 0.00 always.

Sampled at each tick (psi.c): a thread runnable but not running waits for
a CPU; one in reclaim or held at a memory.high stalls for memory; one in
blk_io or the block cache's I/O wait stalls for a disk. "some" while one
of a group's threads does, "full" while all its non-idle ones do (the
machine's cpu full is 0, as Linux's). avg10/60/300 every 2 s with
Linux's factors. The load average: every 5 s, programs running, runnable
or in an uninterruptible sleep.

Not here: triggers (a write to a pressure file: EOPNOTSUPP; systemd-oomd
polls), cgroup.pressure, irq.pressure.

Done when: psitest shows each of the three grow under its own load, for
the machine and a cgroup, and systemd-oomd starts on Rainyday.

## Log

- 2026-12-24: opened.
- 2026-12-24: psi.c: /proc/pressure/{cpu,memory,io}, cpu/memory/io.pressure in every cgroup (the root's the machine's), avg10/60/300 every 2 s, totals; writes (triggers) EOPNOTSUPP; /proc/loadavg real (programs running, runnable or in an uninterruptible sleep, every 5 s). Stalls: blk_io and the block cache's I/O wait (io), memcg reclaim, the OOM path's reclaim and memory.high's wait (memory). psitest: three busy on one CPU 3.0 s of cpu some in 3 s; a cgroup's process sharing its CPU 1.5 s some and full in 3; 64 pages over a memory.high of 1M 1.27 s memory some; load 0.24 after 6 s. gcc and pxx, 2 CPUs; i686, aarch64, MEMCG=n build. Left: systemd-oomd tried; triggers.
- 2026-12-24: systemd-oomd runs on Rainyday: tools/systemdtest.sh with CMDLINE=systemd.wants=systemd-oomd.service (Arch's systemd) reaches multi-user, PASS, and the report's oomctl shows its default memory pressure limit (60% for 30 s) and the system's memory; the report prints oomctl when oomd is active. io pressure grew in the Alpine run (some total 100 ms after memcgtest's disk work); psitest itself covers cpu and memory.
- 2026-12-24: open -> done. done: the files, the averages, systemd-oomd starts
- 2026-12-25: triggers (Linux's PSI monitor; GNOME's low-memory-monitor and Android's lmkd set them): 'some|full THRESHOLD_US WINDOW_US' written to /proc/pressure/X (now 0666, as Linux) or a cgroup's X.pressure; the window 500 ms to 10 s, whole 2 s without CAP_SYS_RESOURCE; one an open file (EBUSY); the last byte not read, as Linux; poll's POLLPRI when the stall in the sliding window (this window's growth plus the last one's for what is left of it) passed the threshold, once a window; POLLERR | POLLPRI with no trigger or the cgroup gone; gone with the file. psitest: a cgroup's 200 ms of 1 s told 0.40 s after its process began sharing its CPU, not while alone; malformed ones refused; unprivileged 1 s refused, 2 s taken. gcc and pxx.

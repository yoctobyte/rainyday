---
id: 0071
type: bug
area: fs
prio: 40
parent: 0070
blocked-by:
owner:
created: 2026-11-27
summary: cgroup v2 for systemd: /sys/fs/cgroup hierarchy, cgroup.procs, events, kill, /proc/pid/cgroup
---

# 0071 cgroup v2: systemd's /sys/fs/cgroup (hierarchy, cgroup.procs, events, kill, /proc/pid/cgroup)

What and why.

Done when: 

## Log

- 2026-11-27: opened.
- 2026-11-27: cgroup v2 in (kernel/cgroup.c): the cgroup2 filesystem (magic 0x63677270), mkdir makes a cgroup with its control files (cgroup.procs, threads, controllers, subtree_control, events, type, kill, max.depth, max.descendants, stat), rmdir only when empty, no other files in it; processes carry their cgroup (fork inherits, cgroup.procs moves a whole process, clone3 CLONE_INTO_CGROUP); cgroup.events' populated tells inotify (IN_MODIFY); cgroup.kill; /proc/<pid>/cgroup; /proc/filesystems. No controllers (cgroup.controllers empty: nothing limited or accounted), no threaded cgroups, no freezer (their files absent, as Linux says it lacks them); xattrs on cgroups not kept (systemd ignores). Checked by hand (mount, mkdir, move, populated, rmdir); systemd 262 builds its slices and scopes on it.
- 2026-11-29: Move permission as Linux (the second audit): write access to the common ancestor's cgroup.procs; clone3 CLONE_INTO_CGROUP checked the same (cgrouptest, in units). systemdtest PASS throughout. Controllers stay absent (nothing limited); systemd copes. Done.
- 2026-11-29: open -> done.

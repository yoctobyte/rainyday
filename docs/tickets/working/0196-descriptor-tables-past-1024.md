---
id: 0196
type: feature
area: proc
prio: 45
parent: 
blocked-by:
owner: rainyday-2
created: 2026-12-23
summary: RLIMIT_NOFILE stops at 1024 (NFILE, a fixed array in each table); podman asks for 1048576 for every container
---

# 0196 Descriptor tables past 1024

A descriptor table is two arrays of NFILE (1024) in the process's files
struct, and RLIMIT_NOFILE's ceiling is that. podman gives each container
1048576 (or the hard limit of the host's service), and crun's setrlimit
then fails; tools/netnscheck-guest.sh passes `--ulimit nofile=1024:1024`
around it (0191). Servers (nginx, databases) ask for more than 1024 too.

A table that grows: allocated in steps, moved under the lock, the readers
that look without it (if any by then: 0192) taken care of.

Done when: ulimit -n 65536 works, a program opens 20000 files, fork and
close_range on such a table are not slower than their number asks for, and
podman runs without --ulimit.

## Log

- 2026-12-23: opened, from 0191's podman check.
- 2026-12-23: open -> working. taken by rainyday-2, on branch night

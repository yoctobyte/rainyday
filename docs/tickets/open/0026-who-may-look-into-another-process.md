---
id: 0026
type: bug
area: proc
prio: 75
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: ptrace/process_vm/pidfd_getfd ignore capabilities and dumpable; /proc/pid/mem is checked at use (mempodipper); maps/cwd/exe/fd links readable by anyone; kernel pointers in /proc.
---

# 0026 Who may look into another process

Audit H5, Medium procfs, setuid personality, pidfd group signal, Low
`uvm_access` items.

- `ptrace_may_attach` (`procvm.c:12`): the target's permitted
  capabilities a subset of the tracer's, and `dumpable`, unless
  `CAP_SYS_PTRACE`. `pidfd_getfd` (`syscall.c:1888`) uses it.
- `/proc/<pid>/mem`: checked and bound to the target's memory at open,
  not at read; "self" means the opener's memory then, not now
  (`procvm.c:25`).
- procfs `maps`, `cwd`, `exe`, fd and ns links: the ptrace check at read
  time, as `environ` and `auxv` have.
- `/proc/net/unix`, `/proc/net/tcp`, fd link names: no kernel pointers
  (an id instead).
- setuid exec clears `PER_CLEAR_ON_SETID` (`elf.c:257`).
- `pidfd_send_signal` to a group checks each member (`syscall.c:1849`).

Done when: `user/accesstest.c` (as root setting up, then as a user): attach to a capability-holding same-uid process fails, `pidfd_getfd` on a setgid program fails, `/proc/<pid>/mem` opened before a setuid exec cannot write it after, and maps of a root process are unreadable; Linux, gcc and pxx.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).

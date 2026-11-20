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
- 2026-11-20: ptrace_may_attach (procvm.c): same real ids, dumpable (every thread of the target), permitted caps a subset of the caller's, else CAP_SYS_PTRACE; pidfd_getfd uses it; set*id/setfs*id now clear dumpable as Linux's commit_creds (cred.c). /proc/<pid>/mem: checked and bound to the target's mm at open (procfs_open from open_at, file->mm held; procfs_mem_rw finds the process still on that mm, else 0); by inode alone (sendfile, loop) EIO. maps, exe, cwd, fd and ns links: ptrace check at read/follow time (EACCES); ramfs walk no longer follows a failed generator's buffer. Pipes and sockets get an id (anon_ino_next): fd links, /proc/net/tcp+udp+unix inode, fstat st_ino; /proc/net/unix Num is 0. Set-id or caps-gaining exec clears PER_CLEAR_ON_SETID before the image is laid out (cred_exec_gains, in proc.c's exec rather than elf.c). pidfd_send_signal PIDFD_SIGNAL_PROCESS_GROUP checks each member (signal_kill_group). uvm_access: no VMA_IO regions; a forced fault of a PROT_NONE page maps it without PTE_U. Also: a forked child's /proc/<pid> was root-owned until it changed ids (procfs_add ran before the creds were copied): procfs_owner after cred_fork. user/accesstest.c (quick list): fails on the old kernel in every case named, passes on gcc and pxx. Left: /proc/<pid> files are not root-owned while non-dumpable (Linux does); statx on a pipe/socket fd still has st_ino 0; ptrace checks use real ids also for /proc (Linux: fsuid).
- 2026-11-20: open -> done. merged to main 2026-11-20; pre-commit set green on gcc and pxx; leftovers in 0059

---
id: 0213
type: feature
area: kernel
prio: 50
parent: 
blocked-by:
owner:
created: 2026-12-24
summary: a program that crashed left nothing: no core file, no core_pattern, nothing for gdb or systemd-coredump
---

# 0213 Core dumps

A program that died of SIGSEGV or SIGABRT left a line in the kernel's log
and nothing else. RLIMIT_CORE was kept and had no effect, there was no
/proc/sys/kernel/core_pattern, and coredumpctl had nothing to list (left
over in 0070).

Done when: user/coretest.c gives the same on Linux and here, gdb reads a
core, and coredumpctl lists a crash.

## Log

- 2026-12-24: opened, and done, in kernel/coredump.c (CONFIG_COREDUMP, with ptrace: every profile but the microcontrollers'). An ELF core as Linux's: each thread's registers, the signal's facts, the auxiliary vector, the files mapped, and the memory /proc/PID/coredump_filter names (MADV_DONTDUMP's left out). core_pattern a file (%p, %e and the rest, core_uses_pid; RLIMIT_CORE; what has the name unlinked first) or a program that reads the core from its standard input (core_pipe_limit; %F: a pidfd as its descriptor 3). WCOREDUMP in the status. None for a process that is not dumpable. The other threads wait at their exit until it is written. A fault's address and code are kept for a process it kills at once.
- 2026-12-24: found on the way, by systemd-coredump and by comparing with Linux 6.18: getpeername on a unix connection whose peer has closed was ENOTCONN (systemd dropped the connection); sendmsg took 64 buffers at most (now 1024, EMSGSIZE past it), and cut a datagram over 64 KiB short while saying it was sent (now EMSGSIZE); open with O_CREAT|O_NOFOLLOW followed a symlink (now ELOOP).
- 2026-12-24: checked: coretest on Linux and here; gdb on a core from here (backtrace with values, both threads, the signal, the files); systemd-coredump and coredumpctl list and info in the systemd guest. Not as Linux: fs.suid_dumpable is not there (as if 0); a core's memory is read while the big lock is held a page run at a time; a thread that does not stop within 5 seconds is left out of it.

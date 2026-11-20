---
id: 0027
type: bug
area: tty
prio: 75
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: Any user connects to 0600 unix sockets, sends ^C to any process group through a pty, steals controlling ttys; VT release signals go to recycled pids; SCM_RIGHTS cycles leak forever.
---

# 0027 Unix sockets and terminals check who is asking

Audit H8, H9, Medium VT_SETMODE and SCM_RIGHTS, Low TIOCSCTTY and pty
modes.

- `find_name` (`net/unix.c:202`): write permission on the socket inode
  for connect and sendto.
- `TIOCSPGRP` (`tty.c:803`): the group exists and is in the terminal's
  session, and the caller's session is that one (master side too).
- `TIOCSCTTY` (`tty.c:838`): no stealing another session's tty without
  `arg=1` and `CAP_SYS_ADMIN`.
- VT `relsig`/`acqsig` owner (`tty.c:672`): cleared when the owner exits
  (or a pid reference).
- pty slaves: group `tty`, 0620 (Linux), not the opener's group.
- SCM_RIGHTS: a per-user limit on descriptors in flight and a collector
  for cycles (`net/socket.c:713`).

Done when: `user/ttyperm.c` and an addition to `user/scmtest.c`: the refusals above as a user, the loops of sockets sent to themselves freed; Linux, gcc and pxx.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-20: unix.c find_name: may(ip, 2) on the socket file (connect, sendto, datagram connect: EACCES). tty.c TIOCSPGRP: as Linux, caller's ctty and session for slave and master alike (ENOTTY), group must exist (ESRCH) and be in the session (EPERM); TIOCSCTTY: EPERM unless a leader without a ctty, another session's tty only with arg 1 and CAP_SYS_ADMIN (its old session loses it); tty_proc_exit (called from proc.c exit) clears a VT_PROCESS hold and completes a pending switch, so a recycled pid gets no relsig; pty slaves uid fsuid, gid 5, 0620. SCM_RIGHTS: per real-uid count of descriptors in flight, ETOOMANYREFS above RLIMIT_NOFILE unless CAP_SYS_RESOURCE/CAP_SYS_ADMIN (urights_charge); a mark-and-sweep collector (unix_gc) run on each SCM_RIGHTS send and after each unix socket release frees unreachable cycles, listeners' unaccepted connections included; take_rights no longer leaks a first SCM_RIGHTS when a second one (or a bad header) follows. Tests: user/ttyperm.c (new, in the quick list) and user/scmtest.c (cycles leave /proc/net/unix; limit; 200 cycles within RLIMIT_NOFILE 16): pass on Linux (root parts skipped), gcc and pxx; on the old kernel every refusal and the cycle/limit checks fail. Left: TIOCSPGRP does not send SIGTTOU to a background caller (Linux's tty_check_change); TIOCSCTTY does not check the file was opened for reading; the in-flight table holds 64 users (a 65th non-exempt user gets ETOOMANYREFS).
- 2026-11-20: 2026-11-20 (lead, after merging fix-tty): unix_bind looked again after mknod (which may sleep): a second bind of the socket meanwhile is EINVAL and its file removed, as Linux, instead of overwriting uinode and leaking the first's hold. The in-flight count is a list per user (freed with the user's last descriptor), not a table of 64. The agent's other worry (stream_send_rights comparing s->peer after a sleep) is not a bug: a released peer clears s->peer, and a connected stream never gets another.
- 2026-11-20: open -> done. merged to main 2026-11-20; pre-commit set green on gcc and pxx; leftovers in 0059

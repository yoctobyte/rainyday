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

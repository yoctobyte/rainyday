---
id: 0092
type: bug
area: tty
prio: 70
parent: 
blocked-by:
owner:
created: 2026-12-10
summary: busybox telnetd -i in the test VM ends each session at once (PuTTY and ReactOS's telnet alike): most likely the kernel's pseudo-terminals (devpts), split from 0091
---

# 0092 telnetd: a telnet session ends at once (pseudo-terminals under busybox telnetd)

In the rulswtest VM, `busybox tcpsvd 127.0.0.1 2323 busybox telnetd -i -l /bin/sh`
takes the connection, then the session ends at once: the client sees the
connection close before a prompt. Seen with PuTTY (-telnet) and ReactOS's
telnet.exe under NOT; telnetd exits 1 without a message. The same clients
work against a plain `sh -i` over the socket, so the network and NOT are
fine. telnetd needs a pseudo-terminal (/dev/ptmx, /dev/pts/N), setsid and
a controlling terminal, then fork/exec of the shell on it: the likely
place is Rainyday's devpts/pty or the session/controlling-terminal path.
(Split from 0091, NOT's list, 2026-12-10, owner: network/kernel matters
are Rainyday's.)

Done when: busybox telnetd serves a shell session in the VM (a login with
a prompt, commands typed, their output), checked in a test; the cause
fixed in the kernel (or shown not to be the kernel's).

## Log

- 2026-12-10: opened.
- 2026-12-10: Not the kernel's. The payload's pxx-built busyboxes (busybox-pxx*, ~/pxx/library_candidates/busybox/.config) have CONFIG_FEATURE_DEVPTS off: their telnetd looks only for BSD ptys (/dev/ptyXX, 'can't find free pty' in syslog) and has no -i/-F/-p (FEATURE_TELNETD_STANDALONE off; 'telnetd -i' died on its option, exit 1). Rainyday's ptys are fine: tools/ptytest.sh (new) runs busybox telnetd from a devpts build (/scratch, gcc, the same source with DEVPTS, STANDALONE, STATIC on) and busybox's telnet on a ptyrun pty: a shell session, a command, its output; user/ptyprobe.c checks telnetd's session steps one by one (vfork, setsid, the slave opened without TIOCSCTTY becoming the controlling terminal, tcsetpgrp, termios). rulswtest BBTELNETD=busybox: ReactOS's telnet under NOT to that telnetd works (busybox telnetd's own documented bug: a NAWS split over reads reaches the shell as junk; the test sends an Enter first). For the pxx side: turn FEATURE_DEVPTS on if telnetd (or anything with getpty) should work with that busybox.
- 2026-12-10: open -> done. cause: the busybox build's config, not the kernel; ptytest added

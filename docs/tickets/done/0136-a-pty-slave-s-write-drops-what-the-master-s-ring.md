---
id: 0136
type: bug
area: tty
prio: 50
parent: 
blocked-by:
owner:
created: 2026-12-12
summary: kernel/tty.c's pty_slave_out drops a byte when the master's ring (TTY_RING, 4 KB) is full and tty_write still returns n: a writer to a pty whose reader is slow loses output silently (NOT's console: 0127)
---

# 0136 A pty slave's write drops what the master's ring has no room for (no wait, no EAGAIN)

What and why. tty_write (kernel/tty.c) puts each byte through t->out; for a pty's slave that is pty_slave_out,
which stores it only `if (t->mtail - t->mhead < TTY_RING)` and otherwise drops it, and tty_write returns n
whatever was kept. So a pty slave's write never blocks (blocking fd) and never gives EAGAIN (O_NONBLOCK): output
past 4 KB that the master has not read yet is lost without a word. Linux blocks the writer (or EAGAIN) until the
master reads.

Found from NOT's side (0127): ntcon's tall-buffer step redraws ~8 KB at once; when ptyrun (the master's reader)
is slow on a busy VM, the redraw's tail and everything after it ("ready for keys") never reach ptyrun. NOT's
console keeps unsent output in a backlog on EAGAIN (0127's first fix), but the kernel never says EAGAIN. Seen
12-12 in the suite: con.raw ends mid-row-20 of the redraw; NOT's dump: nothing staged, nothing in the backlog,
"ready for keys" drawn (dirty 0).

Done when: a pty slave's write takes only what the master's ring has room for: a blocking fd waits for room
(signals end the wait as usual), O_NONBLOCK gives a short count or -EAGAIN; poll's POLLOUT on the slave says
room; the master's read wakes a waiting writer. Echo (input side) unchanged. Checked by: a slave write of 64 KB
with the master read slowly arrives whole; rulswtest's ntcon (and tools/ntcon-stress.sh) never stalls.

## Log

- 2026-12-12: opened.
- 2026-12-12: open -> done. fixed in 654ad03: blocking writers wait, O_NONBLOCK short/EAGAIN, POLLOUT means room; user/ptyfulltest.c (gcc+pxx ok). tools/ptytest.sh fails the same on a Dec 11 kernel: not this change
- 2026-12-12: tools/ptytest.sh PASS on 654ad03 with /bin/busybox (the payload busybox has no sh/telnetd: that was the earlier FAIL)

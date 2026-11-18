---
id: 0048
type: bug
area: fs
prio: 90
parent: 
blocked-by:
owner:
created: 2026-11-18
summary: select read only the first 64 bits of each fd set but looped to nfds: select(256, ...) with a low fd failed EBADF; TinyX's Xfbdev spun on it
---

# 0048 select reads and writes whole fd sets

Found by pixx-cc and pxx2 (2026-11-18) with trace=Xfbdev: pxx-built
TinyX's Xfbdev spun on `select(256, rset, 0) = -EBADF`, 7917 times in
30 s, and never served dwm or st. do_select (syscall.c) read one 64-bit
word of each set but looped fd up to nfds; `want >> fd` for fd >= 64
shifted by fd mod 64 on x86 (undefined in C), so fd 64+k looked wanted
whenever fd k was, fd_get failed, EBADF. Any program passing nfds > 64
(X servers pass 256; FD_SETSIZE is 1024) with low fds set.

Also from the trace, a nice-to-have only (kdrive falls back to its own
keymap): ioctl KDGKBENT (0x4B46) and KDSETLED (0x4B32) are ENOTTY.

Done when: user/selecttest.c (low fds with nfds 256 and 1024, ready fds
at 70 and 130 in their own words, EBADF below nfds, bits past nfds
ignored, the exception set emptied) passes on Linux, gcc and pxx, and
fails on the old kernel.

## Log

- 2026-11-18: opened.
- 2026-11-18: open -> working. claimed by rainyday
- 2026-11-18: fixed: do_select copies each set in once as ceil(nfds / (8*UWORD)) longs (Linux's size; the ESP32's longs are 4 bytes), works on bit arrays up to NFILE, writes the same bytes back; nfds < 0 is EINVAL, past NFILE clamped. selecttest: ok on Linux; old kernel EBADF with {3,70}/{4,130}; new ok. pxx2's selprobe (Xtrans-style AF_UNIX listeners, accept, data, a 1 s select on /dev/tty2): same on old and new (its nfds are small). Units 59/59 at -smp 4 both, make test/test-sh, esp32-hello, Alpine from disk (pxx). KDGKBENT/KDSETLED left open here.
- 2026-11-18: closed for select. KDGKBENT/KDSETLED not done: kdrive works without them; a ticket of their own when something needs them.
- 2026-11-18: working -> done.

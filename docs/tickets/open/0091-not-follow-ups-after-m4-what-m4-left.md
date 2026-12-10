---
id: 0091
type: feature
area: proc
prio: 50
parent:
blocked-by:
owner:
created: 2026-12-10
summary: What NOT's M4 (0084, done) left: smaller gaps found while running real programs, to take as they come up
---

# 0091 NOT follow-ups after M4: what M4 left

M4 (0083; NOT's own win32k for ReactOS's user32/gdi32, 0084) is done: ReactOS's
GUI and console programs and PuTTY run under NOT, on X11, Wayland and the
test backend, with Winsock, consoles on terminals, the host's clipboard
and keyboard layouts. These are the gaps it left, known at its close.
0084's log has older "not yet" lists; many were done later, so recheck
each before working on it.

- Consoles (not/nt_con.c): graphics screen buffers; SetConsoleScreenBufferSize
  (a buffer stays the terminal's size); GenerateConsoleCtrlEvent's process
  groups (all the console's processes get it); close, logoff and shutdown
  events; the console's own window (GetConsoleWindow: none).
- busybox telnetd -i ends a telnet session at once in the test VM (also
  with PuTTY): a pty matter, probably the kernel's devpts, not NOT's.
- iphlpapi's TDI queries for interfaces and addresses (ipconfig, route).
- ICMP errors from a router (TTL expired, host unreachable) are handled
  but untested: the test VM has only lo. Test on the NUC or with a
  network in the VM.
- Menus: the system menu, owner-drawn and bitmap items, messages pumped
  while a menu is open, WM_MENUSELECT, Alt alone and F10 (0084, 12-07;
  recheck).
- Every NT process is Administrator (RID 500) while NOT runs as root:
  serve processes as their own Linux users, SAM accounts for them.
- AltGr levels from X11 are untested (Xvfb here has no level 3).
- taskmgr's and msconfig's pages are placed at fixed pixels made for
  Tahoma; the taller UI face overlaps their tabs.

Done when: the list above is worked through or moved to tickets of its
own.

## Log

- 2026-12-10: opened.

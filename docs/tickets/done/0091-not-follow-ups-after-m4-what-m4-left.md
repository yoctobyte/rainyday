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

- Consoles (not/nt_con.c): SetConsoleScreenBufferSize
  (a buffer stays the terminal's size); GenerateConsoleCtrlEvent's process
  groups (all the console's processes get it); close, logoff and shutdown
  events; the console's own window (GetConsoleWindow: none).
- iphlpapi's TDI queries for interfaces and addresses (ipconfig, route).
- ICMP errors from a router (TTL expired, host unreachable) are handled
  but untested: the test VM has only lo. Test on the NUC or with a
  network in the VM (a test setup matter, not code).
- Menus: the system menu, owner-drawn and bitmap items, messages pumped
  while a menu is open, WM_MENUSELECT, Alt alone and F10 (0084, 12-07;
  recheck).
- AltGr levels from X11 are untested (Xvfb here has no level 3).
- taskmgr's and msconfig's pages are placed at fixed pixels made for
  Tahoma; the taller UI face overlaps their tabs.

Not to do (owner, 2026-12-10):
- NT processes as Administrator: fine. It is NT's idea of the user only
  and gives no Linux root; apps may think what they like.
- Console graphics buffers (CONSOLE_GRAPHICS_BUFFER: a bitmap console
  for NTVDM's DOS graphics modes): no use on a terminal; refused.
- The kernel side of this list went to its own ticket: 0092 (telnetd).

Done when: the list above is worked through or moved to tickets of its
own.

## Log

- 2026-12-10: opened.
- 2026-12-10: Owner: split Rainyday / NOT. telnetd (a kernel pty matter) to 0092; Administrator stays (fine); graphics console buffers dropped.
- 2026-12-10: Router ICMP errors: the kernel drops them (ICMP echo only): kernel ticket 0093. NOT's side (IP_RECVERR, the reply's status) is ready for it.
- 2026-12-10: iphlpapi's TDI queries answered from the host (nt_ipinfo.c: netlink, /proc/net): entity list (IF, AT, CL_NL per interface with an IPv4 address), ENTITY_TYPE_ID, IFEntry, IPSNMPInfo, address/route/ARP tables, TCP/UDP endpoints (counts kept per process so the table never outgrows the count); tcpip's buffer convention. Registry: Tcpip Interfaces\\<adapter>, Connection names, Class DriverDesc, Enum DeviceDesc, PersistentRoutes. rulswtest's VM got a restricted user NIC: ipconfig /all, route print, netstat -an, arp -a and ping's host unreachable (0093) checked. ipconfig's Description line comes out late when redirected: ReactOS prints it with the CRT's buffered printf (theirs, as on Windows).
- 2026-12-10: Consoles: SetConsoleScreenBufferSize (any size; the buffer no longer the terminal's once set) and SetConsoleWindowInfo: the terminal is a window on the buffer, following the cursor as conhost's; GetConsoleScreenBufferInfo tells the window. The terminal's own scrolling still used where the window is at the buffer's bottom. ntcon checks a 100-line buffer (rulswtest).
- 2026-12-10: Consoles: process groups (basesrv's CreateProcess notes CREATE_NEW_PROCESS_GROUP; GenerateConsoleCtrlEvent to a group or all); close (the terminal hung up: CTRL_CLOSE_EVENT, reads answered empty, who stays ended after 5 s), logoff (NOT's SIGHUP) and shutdown (its SIGTERM: CTRL_SHUTDOWN_EVENT, NOT goes when they are gone, 20 s at most). peload ignores SIGHUP (the console's to decide; a handler on an NT thread crashed it); NOT notices console processes killed from outside. ptyrun's hangup; ntcon close mode; rulswtest checks groups, close and shutdown. GetConsoleWindow: none stays (a terminal has no window).
- 2026-12-10: Menus rechecked: the system menu, keys and the loop worked. Added: WM_ENTERMENULOOP/EXITMENULOOP, WM_MENUSELECT (the item, its flags, MF_MOUSESELECT; the closing one), Alt alone and F10 opening the bar (F10 a system key now, as Windows'). ntmenu checks them. Owner-drawn and bitmap items, WM_ENTERIDLE: ticket 0094.
- 2026-12-10: AltGr on X11 checked under Xvfb (German alone: AltGr+e is the euro sign, AltGr+q is @). Found and fixed: with German as the second layout (us,de) AltGr gave plain letters, because the core keymap keeps only four symbols per key. not-x11 now reads the symbols per group through XKB's GetMap; the core mapping is only the fallback.
- 2026-12-10: taskmgr/msconfig tab overlap (owner: scale dialogs). NOT already sizes dialogs by OpenDyslexic's metrics (20 px tall at -11, Tahoma 13); the overlap comes from the apps' fixed page pixels (taskmgr 15,30; msconfig 10,32). Marked patches not/reactos/0006, 0007: after the tabs are inserted, each page moves down to TabCtrl_AdjustRect's area when the header reaches lower; it does not move with Tahoma. Built by ros-build.sh; not-bundle takes patched programs. Not yet seen in a picture (rulswtest APP needs ROS_SYSTEM32).
- 2026-12-10: Picture check: taskmgr (patched, OpenDyslexic) shows its pages below the tabs. Its status bar parts are fixed pixels too and clip their text (left as is). msconfig could not be checked in rulswtest's APP mode: the ISO's msconfig fails there too (LoadLibraryExW(comctl32.dll) c0000135), so it is the APP setup, not the patch.
- 2026-12-10: Picture check: msconfig (patched, OpenDyslexic) shows its General page below the tabs. Its APP run had stalled on the service manager (SvcctrlStartEvent), not comctl32: it needs APPBG="services.exe lsass.exe" (rulswtest notes it). The comctl32 c0000135 is ReactOS's own: comctl32 makes its activation context from the bare winsxs\manifests file, so ntdll looks for comctl32.dll beside the manifest; only ScrollBar's theming is skipped.
- 2026-12-10: open -> done. list worked through: owner-drawn/bitmap menu items, WM_ENTERIDLE to 0094; kernel side to 0092, 0093

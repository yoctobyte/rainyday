---
id: 0123
type: feature
area: proc
prio: 20
parent: 0083
blocked-by:
owner:
created: 2026-12-12
summary: not-wl exports its window (xdg-foreign) so the portal's dialogs stay over it
---

# 0123 not-wl: the portal's dialogs owned by NOT's window (xdg-foreign export, wayland:HANDLE)

What and why.

Done when: 

not-portal passes the owner as "x11:XID" under not-x11; under not-wl it passes none, so the portal's dialog is not
kept over NOT's window. The fix: zxdg_exporter_v2 (xdg-foreign-unstable-v2) export of the owner's toplevel in not-wl,
the handle passed as NOT_PARENT_WINDOW=wayland:HANDLE; not-portal already passes it through. Small; from 0122.

## Log

- 2026-12-12: opened.
- 2026-12-12: Done: not-wl binds zxdg_exporter_v2 when the compositor has it, exports each toplevel when it's shown (destroyed with it), and keeps the handle event's string. A chooser asked for an owner gets NOT_PARENT_WINDOW=wayland:HANDLE; not-portal passes a wayland: value through as the portal's parent_window. Without an exporter nothing changes. Checked: tools/not-wl-foreign-test.sh (host: a headless sway from an Alpine root, run through its musl loader; not-wl-test drives not-wl; the chooser got wayland:<handle> for both requests) PASS; not-portal-test (the wayland: parent passed on) PASS; notwltest (VM, Weston: no exporter) PASS.
- 2026-12-12: open -> done. xdg-foreign export; checked under sway and Weston

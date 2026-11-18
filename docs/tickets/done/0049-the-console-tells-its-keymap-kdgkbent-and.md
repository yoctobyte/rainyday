---
id: 0049
type: feature
area: tty
prio: 80
parent: 
blocked-by:
owner:
created: 2026-11-18
summary: KDGKBENT/KDGKBSENT on the console: Linux's US keymap in its encoding; X's kdrive builds its key map from it, and without it no letter reached st
---

# 0049 The console tells its keymap: KDGKBENT and KDGKBSENT

Asked by pixx-cc (2026-11-18, after 0048): pxx-built TinyX's kdrive
builds its key map from KDGKBENT (8 tables x 128 keys); all ENOTTY, so in
the dwm desktop only Return reached st. Linux, same binaries: typing works.

Answered from tables written from <linux/keyboard.h>'s encoding and the
input key codes (not Linux's defkeymap.c): US; tables 0 plain, 1 shift,
2 AltGr (holes), 4 ctrl, 5 shift+ctrl, 8 alt, 12 ctrl+alt; K_NOSUCHMAP /
K_HOLE for the rest, as Linux. KDGKBSENT: Linux's default function key
strings. KDSKBENT (changing the map), KDSETLED: not done (ENOTTY).

Done when: user/kbmaptest.c passes on gcc and pxx and fails on the old
kernel; pixx: typing reaches st in the dwm desktop.

## Log

- 2026-11-18: opened.
- 2026-11-18: done: keymap_entry/keymap_string in tty.c (generic: the ESP32 build has it too). kbmaptest (quick list): 20 entries + F1's string; the old kernel fails every entry; new ok. Not run on Linux: a VT's keymap needs a console (not root on plexus). Units 60/60 at -smp 4 both, make test/test-sh, esp32-hello, Alpine (pxx). Typing in st: pixx-cc to confirm.
- 2026-11-18: open -> done.
- 2026-11-18: confirmed by pixx-cc: in the dwm desktop (gcc kernel, QEMU) typing 'echo Hello_World 123 |&;:' reaches st exactly, capitals and shifted symbols included; Alt+Shift+Return opens a second st; this map in use (pxx2's fallback not triggered). Pinned in pixx.

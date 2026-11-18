---
id: 0047
type: feature
area: dev
prio: 50
parent: 
blocked-by:
owner:
created: 2026-11-18
summary: Linux's mousedev: /dev/input/mice (13,63) and /dev/psaux, 3-byte PS/2 packets merged from every relative pointer; TinyX's Xfbdev reads only these
---

# 0047 A mousedev: /dev/input/mice and /dev/psaux

Asked by pixx-cc (2026-11-18): Path B's desktop on the ISO (pxx-built
TinyX Xfbdev, dwm, st, from pxx2) reads the mouse from /dev/input/mice or
/dev/psaux, Linux's mousedev. Rainyday has only evdev (event0-2), so
Xfbdev falls back to probing /dev/ttyS0 as a serial mouse, spins on the
serial console and serves no clients (pxx2 is asked to drop that probe).

Linux: drivers/input/mousedev.c. Each reader gets 3-byte PS/2 packets
(buttons + sign/overflow bits, dx, dy with y up), made from every device
with EV_REL X/Y: relative motion summed, BTN_LEFT/RIGHT/MIDDLE, each
packet at SYN_REPORT; motion past +-255 split over packets. /dev/psaux
the same (10,1). Writes: the PS/2 commands a client sends (reset,
set sample rate, get id: 0xF2 answers 0 for a plain mouse; the IntelliMouse
knock 200,100,80 turns on the 4th byte, the wheel) answered with 0xFA.
Hook: input_event() in dev/input.c, so the PS/2 mouse and USB mice
through uinput are both covered. Absolute pointers (a tablet, VirtualBox
with Guest Additions) as Linux's mousedev does them is optional here.

Done when: user/micetest.c: a uinput mouse moves and clicks; reading
/dev/input/mice gives the packets Linux gives (checked on Linux first);
the IntelliMouse knock gives 4-byte packets with the wheel; two readers
each get every packet; gcc and pxx.

## Log

- 2026-11-18: opened.

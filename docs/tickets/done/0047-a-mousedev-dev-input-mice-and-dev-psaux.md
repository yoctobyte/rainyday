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
- 2026-11-20: Done: mousedev in kernel/dev/input.c, after Linux's drivers/input/mousedev.c (6.12): /dev/input/mouseN (13, 32+N) per pointer, /dev/input/mice (13,63) and /dev/psaux (10,1) for all; the devices it takes as Linux's mousedev_ids (a mouse, a wheel, a tablet with touch or a button and ABS_X/Y; not touchpads, BTN_TOOL_FINGER: Linux's finger-to-motion and tap emulation is not done); PS/2, IntelliMouse (ID 3, wheel byte) and Explorer (ID 4, 4-bit wheel, buttons 4 and 5) packets; the knocks, get ID, get info, reset, poll; an absolute pointer as relative motion on a 1024x768 screen, each reader's pointer starting in the middle; a grab keeps a device's events from mousedev, as Linux. /proc/bus/input/devices in Linux's format (H: Handlers=mouseN eventN, sysrq kbd ... leds for keyboards; B: bitmaps as Linux prints them); /proc/devices lists 13 input. user/micetest (uinput mouse and tablet; two readers of mice, mouseN, psaux; packets printed): passes on Alpine's linux-lts 6.18.64 (tools/micetest-linux.sh) and its output is byte for byte Linux's, but for the device numbers (Rainyday has its PS/2 keyboard and mouse too). In the quick list. inputtest's device part also reads /dev/input/mice where the pointer has a mouse handler: QEMU's USB tablet through drivers/usbhid (usbtest, both rounds, gcc and pxx) and QEMU's PS/2 mouse (a one-off QMP run, gcc and pxx) give motion and a click there. VirtualBox: pixx-cc tests it.
- 2026-11-20: open -> done. mousedev, /proc/bus/input/devices, micetest = Linux

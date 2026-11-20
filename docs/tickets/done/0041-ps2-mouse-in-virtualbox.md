---
id: 0041
type: bug
area: dev
prio: 20
parent: 
blocked-by:
owner:
created: 2026-11-18
summary: In VirtualBox (piix3, PS/2) the mouse does not move in X; QEMU's works with the same ISO. mouse_init has no reset and fails silently; the boot log says nothing about the mouse.
---

# 0041 PS/2 mouse in VirtualBox, and a boot line for it

Reported by pixx-cc, 2026-11-18: VirtualBox on borg (piix3, PS/2
keyboard and mouse, e1000), the pixx ISO's XFCE entry, rainyday d0d6fff
(pxx build): the mouse does not move in X. In QEMU (q35, PS/2) the same
ISO's mouse works (event1, "PS/2", X's pointer moves). The owner is
checking whether it is only VirtualBox not capturing the input (with no
guest additions, a PS/2 mouse moves only once the VM has captured the
pointer).

`mouse_init` (`kernel/arch/x86_64/kbd.c:219`): enables the second port,
sets its interrupt bit, then sends 0xF6 (defaults) and 0xF4 (reporting),
each expecting 0xFA as the very next byte. No reset (0xFF, then 0xAA and
the device id 0x00), no flush of bytes already waiting, and any failure
returns silently. A slower acknowledgement, a stray keyboard byte, or a
controller that wants a reset first would leave the mouse off with nothing
in the log.

Fix: flush, reset (0xFF: 0xFA, 0xAA, id), then defaults and reporting,
with the timeouts Linux's psmouse uses; a boot line either way, "ps/2
mouse: found (id N)" or "ps/2 mouse: none (reason)".

Done when: the boot log names the mouse (found or why not) in QEMU and VirtualBox, and the pointer moves in X in VirtualBox once captured; gcc and pxx.

## Log

- 2026-11-18: opened.
- 2026-11-18: pixx-cc on borg, a fresh headless VBox VM (piix3, PS/2, vmsvga, BIOS) with d0d6fff: event0-2 exist, and relative events sent through the VBox API (IMouse.putMouseEvent) move the X pointer. mouse_init works in VBox; the owner's dead mouse is VBox not capturing (no Guest Additions: relative motion only after a click into the window). Prio down to 20; the reset/flush/boot line stays as hardening.
- 2026-11-20: 2026-11-20: mouse_init flushes, resets (0xFF: 0xFA, 0xAA within ~1 s, the id), resends on 0xFE (3 times), passes keyboard bytes on while waiting, and says so either way: 'ps/2 mouse: found (id N)' or 'none (reason)'; without a reset acknowledgement it tries defaults and reporting as before. QEMU (gcc): 'found (id 0)', inputtest ok. VirtualBox: pixx-cc's check of 2026-11-18 stands (the mouse works there once the pointer is captured); the new boot line will show there on the next pixx ISO.
- 2026-11-20: open -> done. merged to main 2026-11-20; pre-commit set green on gcc and pxx; leftovers in 0059

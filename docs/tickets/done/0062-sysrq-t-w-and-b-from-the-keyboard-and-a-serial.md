---
id: 0062
type: feature
area: tty
prio: 25
parent: 
blocked-by:
owner:
created: 2026-11-21
summary: Magic SysRq (Alt+SysRq+key on the PS/2 and USB keyboards, BREAK then a key on the serial console, /proc/sysrq-trigger): t tasks and where they sleep, w the blocked ones, b reboot; kernel.sysrq limits as Linux
---

# 0062 SysRq: t, w and b from the keyboard and a serial BREAK

pixx-cc (2026-11-21): a hang with the shell dead and the CPUs idle (it
was pixx's own: the shell on a VT with no serial end) had no way in.
Linux's Magic SysRq is that way in. Wanted: t (each task: pid, name,
state, what it sleeps on, its kernel stack if cheap), w (only the ones
in uninterruptible sleep), b (reboot at once), from Alt+SysRq+key on
the keyboard (arch/x86_64/kbd.c, and usbhid's keyboards through uinput),
a BREAK and then the key on the serial console (for headless boxes), and
/proc/sysrq-trigger (root). kernel.sysrq (/proc/sys/kernel/sysrq) gates
the keyboard and serial ones as Linux's bitmask does (default: Linux's
distribution default, 176 = sync, remount ro, reboot; t and w need
debug dumps, bit 8, so a box has to ask for them). Its output goes to the
kernel log and the console, under the big lock (a dump while another CPU
holds it: say so and print what is safe).

The H: line of /proc/bus/input/devices said "sysrq kbd" as Linux's does;
since 2026-11-21 it says "kbd" until this is done.

Done when: t, w and b work from QEMU's PS/2 keyboard (sendkey), the
serial console (BREAK) and the file; kernel.sysrq refuses what its mask
leaves out; a test for each, gcc and pxx.

## Log

- 2026-11-21: opened.
- 2026-11-26: done: kernel/sysrq.c (t every task: pid, parent, name, state, the channel it sleeps on, its deadline; w those in D; b restart at once; h or another key the list), from any keyboard (Alt+SysRq+key in console_key, before the console's mode: PS/2, and USB's through uinput; Alt+PrtSc's 0x54 as KEY_SYSRQ; the key and its release kept from the console), the serial console (a BREAK, LSR bit 4, then the key within 5 s) and /proc/sysrq-trigger (root, 0200, no mask). kernel.sysrq at /proc/sys/kernel/sysrq, Linux's bits (8 dumps, 128 reboot; 1 all, 0 none), default 176. A sleep signals do not end shows as D (also in /proc/PID/stat). H: line says "sysrq kbd" again. Tests: user/sysrqtest.c (the files, the mask, a user refused, t's list in the kernel log), tools/sysrqcheck.sh (QEMU's sendkey alt-sysrq-t, a serial BREAK through a muxed socket, a plain w ignored, the default mask refusing t), ok on gcc and pxx; in units and regress. Limit: SysRq runs in the interrupt, under the kernel lock: if one CPU holds the lock for ever, SysRq never runs (an NMI path would be the next step).
- 2026-11-26: open -> done.

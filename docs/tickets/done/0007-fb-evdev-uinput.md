---
id: 0007
type: feature
area: dev
prio: 50
parent:
blocked-by:
owner: 
created: 2026-11-14
summary: /dev/fb0, evdev and uinput, the interfaces userland drivers and X use.
---

# 0007 `/dev/fb0`, evdev and `uinput`

State: done (2026-11-14).

The generic interfaces a desktop and userland drivers need: `/dev/fb0`
(fbdev ioctls, mmap) over the boot framebuffer; `/dev/input/event*`
(evdev) fed by the PS/2 keyboard and a PS/2 mouse; `/dev/uinput`, so a
process can create input devices. Linux is the reference; tests in
`user/` run on Linux first.

Done when: a test program draws on `/dev/fb0`; `evtest`-style reading of
the keyboard works; a `uinput` device made by a test shows up as an
event device and its keys reach a reader.

## Done

- `dev/fb.c` (unit FB): `/dev/fb0` over the loader's direct-RGB
  framebuffer, one mode; read/write/lseek, the FBIO* ioctls with Linux's
  layouts, shared mmap (VMA_IO regions, uncached). `KDSETMODE` keeps the
  text console off it. `user/fbtest.c` needs a GRUB boot (QEMU `-kernel`
  gives no pixel framebuffer; there it says so and passes).
- `dev/input.c` (unit INPUT): input devices, `/dev/input/eventN` (major
  13), a queue per reader with SYN_DROPPED on overflow, the EVIOC* ioctls
  (ids, name, bits, key state, abs, grab, revoke, clock), writes injected.
- `dev/uinput.c`: `/dev/uinput`, UI_SET_*BIT, UI_DEV_SETUP or the older
  write of `uinput_user_dev`, UI_ABS_SETUP, CREATE, DESTROY, GET_SYSNAME.
- PS/2 (`arch/x86_64/kbd.c`): the keyboard as Linux key codes, the mouse
  (port 2, IRQ 12) as buttons and relative motion; both whether or not
  there is a screen.
- `user/inputtest.c` (the uinput part runs in the quick check);
  `inputtest ps2` with keys and mouse sent through QEMU's monitor.
- Found on the way: EFER.NXE was never set, so any PTE_NX page faulted
  forever. Fixed in `arch/x86_64` (on when CPUID has it).

## Not yet (when a client needs it)

- `/sys/class/input/*` and uevents: libinput and udev find devices there.
- `KDSKBMODE` (K_OFF, so a desktop's keys do not also reach the shell),
  keyboard LEDs, MSC_SCAN, wheel mice (IntelliMouse handshake), touchpads.
- uinput force feedback; mode setting on `/dev/fb0` (KMS/DRM is its own ticket).
- Not run on Linux first: a uinput device on the workstation would type
  into its desktop. The test follows Linux's documented behaviour.

## Log

- 2026-11-18: moved into the ticket folders (status was the State line above).

# 0007 `/dev/fb0`, evdev and `uinput`

State: in progress. `/dev/fb0` done (user/fbtest.c, run on a GRUB-booted kernel: the QEMU -kernel boot has no pixel framebuffer, so there it passes as "no framebuffer"); evdev and uinput next.

The generic interfaces a desktop and userland drivers need: `/dev/fb0`
(fbdev ioctls, mmap) over the boot framebuffer; `/dev/input/event*`
(evdev) fed by the PS/2 keyboard and a PS/2 mouse; `/dev/uinput`, so a
process can create input devices. Linux is the reference; tests in
`user/` run on Linux first.

Done when: a test program draws on `/dev/fb0`; `evtest`-style reading of
the keyboard works; a `uinput` device made by a test shows up as an
event device and its keys reach a reader.

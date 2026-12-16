---
id: 0147
type: feature
area: dev
prio: 55
parent: 
blocked-by:
owner:
created: 2026-12-13
summary: the kernel log (from boot, replayed) and a getty on ttyACMn/ttyUSBn served by usbhid; an ESP32 bridge forwards it to plexus; for ford and the NUC when the network fails
---

# 0147 kernel console on a USB serial port (ttyACM/ttyUSB through usbhid): the log, replayed from boot, and a login, for boxes without a serial line

Asked by the owner through poke (2026-12-13): a test box whose network
fails (ford's 0086 boots) shows nothing; a USB serial dongle or an ESP32
(native USB CDC-ACM on an S3, or CP210x/CH34x on a dev board) on the box,
forwarded over Wi-Fi or USB to plexus, would carry the console.

What exists: usbhid serves CDC-ACM and the CP210x/CH34x/FTDI bridges as
ttyACMn/ttyUSBn through the kernel's tty-host (acm.c); a getty there is
only an inittab line (the userland's). What is missing: the kernel's log
on it. The console goes to the 8250 serial line and the screen only.

Plan: rainyday.console=ttyACM0 (or ttyUSB0) adds a sink to kprintf that
writes into that tty-host tty once it exists, starting with the log ring
from boot (klog_copy), so the lines from before USB came up arrive too,
as long as the kernel lives that long. Output never waits for the
driver: a full ring drops (counted), it does not block kprintf. A panic
path tries one last flush. Limits, to say in the docs: nothing before
usbhid runs (an early hang shows only through 0148's RAM log or a real
serial line); it rides on rumpusb/usbhid, the parts that sometimes fail.

Done when: on the NUC (or ford), with an ESP32-S3 as the dongle (never
the NUC's C3), the boot log from 0.000000 on and a root login reach
plexus through the S3; unplugging and replugging it loses nothing but
what the ring dropped.

## Log

- 2026-12-13: opened.
- 2026-12-16: 2026-12-16: the kernel side: rainyday.logtty=ttyACMn|ttyUSBn. When usbhid's tty-host tty of that name appears, the log goes there from the oldest line kept (the boot's from 0.000000, as the 64 KiB ring still holds them), then each new line; without '<p>', CR LF. It never waits on the driver: the port's output ring (4 KiB) is topped up from the log ring as the driver reads; what the log ring overwrote meanwhile is skipped and said ('[logtty: N bytes of the log lost]'); an unplug keeps the place, a replug goes on from it. tools/logttytest.sh (QEMU usb-serial, an FTDI, on xHCI; rumpusb + usbhid -b): boot lines, a later line, a line written while unplugged and one after the replug all arrive, CR LF: ok on gcc and pxx kernels. Left: a getty on the same port (the image's inittab), and the hardware check (an ESP32-S3 on the NUC or ford, never the NUC's C3; none is plugged in now: needs the owner).
- 2026-12-16: the login: tools/live/rainyday-ttylogin (inittab ::once in mklive): with rainyday.logtty=NAME it waits for /dev/NAME, runs a root login there (setsid -c: the port its controlling terminal), and again after an unplug. logttytest.sh now drives the port both ways (a socket chardev): a command typed there runs as root and its output comes back: ok. Left: the hardware check (an ESP32-S3 on the NUC or ford; needs the owner).

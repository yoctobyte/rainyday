---
id: 0089
type: feature
area: dev
prio: 2
parent: 
blocked-by:
owner:
created: 2026-12-07
summary: class drivers for USB devices under rumpusb: input, serial, storage, video
---

# 0089 USB class drivers under rumpusb (route B): keyboards/mice, serial, storage, video

## The problem
With USBDRIVER=rumpusb (mklive), every device is rdusb's and only reaches programs raw, through usbfs and libusb. Nothing gives /dev/input for keyboards and mice, /dev/ttyACM for CDC-ACM (ESP32-S3), /dev/sdX for mass storage, or video. With usbhid the reverse holds: input works, but nothing else does. The owner expects plugged-in devices to work.

## Plan
Class drivers as usbfs clients: separate processes over /dev/bus/usb, each driver isolated, the one controller staying rumpusb's:
1. HID: usbhid's report parsing as a usbfs client (interrupt IN), feeding the kernel's input devices as usbhid does now. That gives back keyboards and mice under rumpusb.
2. CDC-ACM and USB-serial bridges: ttys from userland drivers (the kernel needs a pty-like way in; check what exists). Named as udev does (owner 12-07: compatible where there is sense in it): CDC-ACM /dev/ttyACMn (major 166), bridges /dev/ttyUSBn (188), each with its sysfs device and uevent, so that Alpine's eudev rules make /dev/serial/by-id/usb-<vendor>_<product>_<serial>-ifNN and /dev/serial/by-path.
3. Mass storage: BOT/SCSI over bulk, served as a block device (needs a userland block-device interface in the kernel).
4. UVC video: later (v4l2 is a big surface).
Not chosen: NetBSD's class drivers (uhidev/ukbd, umass, ucom) inside rumpusb. They are possible, but every class would then sit in one process with the controller, and each would still need a kernel way in.
Seen 2026-12-07 on the NUC: the 1908:3272 camera on xHCI port 1 never enumerates under NetBSD's xhci ("uhub1: device problem, disabling port 1"); under Linux it does (uvcvideo + audio). The owner says it sits in a Wi-Fi/Bluetooth pairing mode (blue LED). A separate bug to chase.

Done when: a keyboard, an ESP32-S3 (ttyACM) and a USB stick work under USBDRIVER=rumpusb on the NUC.

## Log

- 2026-12-07: opened.
- 2026-12-11: Step 1 (and storage, network adapters) done as one piece: drivers/lib/usbfs.c, a 'controller' for usb.h's class drivers made of the kernel's usbfs. Each /dev/bus/usb node is a usbdev: descriptors read from the node (the configuration in use from sysfs; the first one set if none is), control/bulk/clear-halt as usbdevfs ioctls, interrupt-IN and bulk-in streams as URBs reaped and resubmitted; interfaces claimed only when a class driver uses them, so a libusb program keeps everything else (the NUC's SDR stick streamed on beside it, untouched). Hubs left to rumpusb. Hotplug: /dev/bus/usb looked at again every second, ENODEV/POLLHUP is gone. Waiting: usbhc_fds (a new optional op: one pollfd per device; the vfio controllers keep their one fd). usbhid -b [ROOT] runs usbhid's own hid.c, storage.c (nbd) and ether.c on it; mklive's USBDRIVER=rumpusb now also starts usbhid-bus (usbhid -b -w). Tests: tools/rumpusbtest.sh with USBHID=drivers/build/usbhid: QMP types A and moves/clicks the tablet (user/inputtest ok), the stick is nbd0 and its block 0 reads, all three let go at SIGTERM, rumpusb still up: PASS. usbtest xhci, ehci and the pxx build: PASS. NUC (by hand, running head image): the HP keyboard became an input device; msibench afterwards 4.16 MB/s, 0 lost. Open: usbhid -b runs as root, not confined (it opens device nodes as they come: a held directory fd plus a seccomp list would do it); CDC-ACM (the ESP32-S3) as /dev/ttyACMn needs a kernel way in for userland ttys; a full mklive on the NUC after the watchdog soak.
- 2026-12-11: usbhid -b confined: confine_root_with (drivers/lib/confine.c: a mount namespace whose root is an empty read-only tmpfs with only /dev/bus/usb bound in writable and /sys read-only), confine_drop_caps (bounding set emptied, capset to nothing, no new privileges: root's ids kept, as the nodes are root's 0660, but no capability), then a seccomp list (the vfio one's plus openat, getdents64, fcntl). uinput handles preopened before. rumpusbtest checks the driver's Seccomp 2, CapEff and CapBnd 0: PASS with the gcc and pxx builds; usbtest xhci PASS. Seen: /proc/PID/root read from outside shows the outer /tmp, not the driver's own mount there (procfs resolves another namespace's root in the reader's mounts): a procfs inaccuracy, not a way out.
- 2026-12-11: CDC-ACM's kernel way in: /dev/tty-host (tty.c; misc 10:247, 0600). Opening it (CAP_SYS_ADMIN) gives a pty master a driver serves as a device's tty: packet mode (TIOCPKT, now real for every pty: a status byte, 0 then data, or control bits alone); the tty's termios changes and its DTR/RTS (TIOCMGET/SET/BIS/BIC, a tty-host's only: plain ptys still ENOTTY) come to the master as TIOCPKT_IOCTL, read back with TCGETS2 and TIOCMGET; the master sets the device's DCD/DSR/CTS/RI. TTYHOST_ALIAS (0x54E0) names it /dev/ttyACMn (166:n) or /dev/ttyUSBn (188:n), 0660 group dialout, the lowest number free; the node goes when the master closes (new opens ENXIO/ENOENT). A tty-host master returns EAGAIN, not EIO, when the program closes the tty (the device stays for the next opener). TTYHOST_NEW (0x54E1) makes another tty-host master through one, so a confined driver needs only one opened while it had the capability. user/ttyhosttest (quick list): names, termios and DTR reports, lines both ways, close and reopen, TTYHOST_NEW, plain ptys unchanged, the name gone: ok (also with invariants=1); ttytest ok; gcc and pxx build. Next: the CDC-ACM class driver in usbhid.
- 2026-12-11: CDC-ACM class driver: drivers/usbhid/acm.c. The communication interface (class 2/2, Union, SERIAL_STATE notifications) and its data interface's bulk pair; each one a tty made through /dev/tty-host (opened once while root, before confinement; TTYHOST_NEW per device) and named ttyACMn; bulk-in to the tty, the tty's data out (a zero-length packet after whole packets); TIOCPKT_IOCTL becomes SET_LINE_CODING (rate, stop bits, parity, data bits) and SET_CONTROL_LINE_STATE, each only when it changed; DTR/RTS never touched before a program sets them (an ESP32's reset and boot pins); SERIAL_STATE to the tty's DCD/DSR/RI. Both usbhid modes (vfio and -b). Built (gcc, pxx); QEMU has no CDC-ACM device to try it with; the NUC's ESP32-S3 next, after the watchdog soak (its running kernel predates /dev/tty-host: 'no /dev/tty-host', as meant).
- 2026-12-11: NUC, head image (full mklive at 5e33366; usbhid-bus confined, -b): the USB serial device enumerated as /dev/ttyACM0 (166:0, root:dialout 0660). Through it: DTR/RTS reset sequences (TIOCMSET -> SET_CONTROL_LINE_STATE) reset the chip, whose ROM boot log came in (bulk-in -> tty, ~2 KB), and a ROM SYNC frame went out (tty -> bulk-out) and was answered (SLIP replies). Both directions and the line state work. The device turned out to be an ESP32-C3, not an S3 (303a:1001 is shared; the ROM banner says esp32c3); C3s are hands-off, so it was left as it was and no more tests ran on it. Further ACM tests need an S3 or the owner's OK for this one.

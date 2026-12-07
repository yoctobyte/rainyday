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

# 0011 First userland driver: USB keyboard and mouse

State: open (after 0007, 0008, 0009)

A USB stack as a process (source per 0009), running as its own driver
user over the device gate, driving QEMU's (and VirtualBox's) xHCI,
feeding keyboards and mice into `uinput`. The first real use of the
whole design, and the first piece real hardware needs.

Done when: in QEMU with `-device qemu-xhci -device usb-kbd -device
usb-tablet`, key presses and pointer motion reach `/dev/input`; killing
the driver process leaves the kernel running and restarting it works.

Plan per `docs/rump-usb.md`: first a trial on Linux (Alpine in QEMU,
gcc, Linux VFIO, `qemu-xhci`): NetBSD's usb/xhci plus a small rump
component for uhidev/ukbd/ums (none exists in the current tree), events
bridged to uinput. Then the same with pxx (gaps to pxx), then on
Gibux's gate. Fallback if rump's build defeats us: our own small xHCI +
HID driver, possibly starting from coreboot libpayload's (BSD).

# 0011 First userland driver: USB keyboard and mouse

State: open (after 0007, 0008, 0009)

A USB stack as a process (source per 0009), running as its own driver
user over the device gate, driving QEMU's (and VirtualBox's) xHCI,
feeding keyboards and mice into `uinput`. The first real use of the
whole design, and the first piece real hardware needs.

Done when: in QEMU with `-device qemu-xhci -device usb-kbd -device
usb-tablet`, key presses and pointer motion reach `/dev/input`; killing
the driver process leaves the kernel running and restarting it works.

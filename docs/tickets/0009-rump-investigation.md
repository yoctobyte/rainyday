# 0009 Investigate NetBSD rump kernels for USB

State: done: `docs/rump-usb.md` (recommendation: rump, after a trial on Linux with VFIO)

Is rump alive and buildable today (NetBSD-current, buildrump.sh,
rumprun's state)? What does its host layer (rumpuser) need from Rainyday:
threads, memory, clocks, PCI/DMA/interrupt hypercalls? Can the USB stack
(xHCI, HID, umass) run as a process over the device gate and feed
`uinput` / NBD? Licences of every piece. Can pxx compile it (C, GCC
reference)? Alternatives if not: a FreeBSD USB shim, or our own small
xHCI with HID boot protocol from the public specifications.

Done when: a report in `docs/` with a recommendation for 0011.

---
id: 0009
type: research
area: gate
prio: 50
parent:
blocked-by:
owner: 
created: 2026-11-14
summary: Whether NetBSD's rump kernels can serve USB and NICs as processes: yes (docs/rump-usb.md).
---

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

## Log

- 2026-11-18: moved into the ticket folders (status was the State line above).

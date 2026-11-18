---
id: 0046
type: bug
area: dev
prio: 70
parent: 
blocked-by:
owner:
created: 2026-11-18
summary: drivers started together find each other's VFIO group busy while checking its class; with -w a rumpnic or usbhid then sleeps for ever
---

# 0046 Drivers started together wait for a busy group

Reported by pixx-cc (2026-11-18): the Alpine desktop image's inittab
starts usbhid.1-4 and rumpnic.1-2 at once. find_nic (rumpnic.c) and
find_usb (usbhid.c) open every /dev/vfio group to read its class, and a
group opens only once (EBUSY), so a rumpnic that met the NIC's group
while a usbhid was looking at it found nothing (ENODEV) and, in -w mode,
pause()d for ever: the card gated, no eth1, until killed by hand.

Fix: the finders note a busy group; in -w mode, when they found nothing
but something was busy, they look again once a second, ten times, and
only then wait for ever. (Not by exiting on EBUSY: a group busy because
its driver runs stays busy, and init would respawn us every 5 s.)

Done when: tools/rumpnictest.sh HOLD=3 DRIVER_ARGS=-w (the group held
open as rumpnic starts) passes; it fails with the old rumpnic.

## Log

- 2026-11-18: opened.
- 2026-11-18: open -> working. claimed by rainyday
- 2026-11-18: fixed: find_nic/find_usb retry while a group was busy, -w only (ten tries, 1 s apart). tools/rumpnictest.sh HOLD=SECS holds the group (a shell's fd 3) as rumpnic starts: the Nov-15 rumpnic gives up (FAIL), the new one sees EBUSY three times and takes the card (PASS). Also passing: rumpnictest (e1000, rtl8139, IOMMU=1 -u150), usbtest (hub, hotplug, ir, -u 150; and -w), usbstoragetest. pixx starts rumpnic 3 s later meanwhile; that delay can go.
- 2026-11-18: working -> done.

---
id: 0038
type: research
area: gate
prio: 60
parent: 0016
blocked-by:
owner:
created: 2026-11-18
summary: USB descriptors, HID reports, xHCI/EHCI/OHCI/UHCI schedules and rump's glue take lengths from the device: a hostile USB stick should crash at most its own process, and better not even that.
---

# 0038 Drivers parse hostile devices safely

Audit item 11 and "not covered". `drivers/lib/usb.c:205` (hub endpoint
over-read), `drivers/usbhid/hid.c:143` (shift by -1), the schedule code in
`drivers/lib/*hci.c`, `drivers/rumpnic`'s rumpuser glue.

Read them as an attacker's device would drive them, and fuzz the
descriptor and report parsers on the host (they are plain C: a small
harness with libFuzzer or AFL, outside the tree's build). This is defence
in depth: 0039 shows what a compromised driver still cannot do.

Done when: the parsers fuzzed for an hour each with no finding left open; the schedule code read; findings filed.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).

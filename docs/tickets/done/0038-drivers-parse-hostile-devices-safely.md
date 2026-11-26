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
- 2026-11-26: Read as a hostile device drives them, and fuzzed (tools/fuzz-drivers: libFuzzer, ASan and UBSan, on the host). Found and fixed: (1) every configuration walker checked a descriptor fits the configuration but not that it is as long as its type: a 2-byte 'endpoint' or 'interface' at the end made the readers of bytes 2..8 read past it (usbhid.c's interface and endpoint, usb.c's hub endpoint loop, which had no fit check at all, storage.c's and ether.c's SuperSpeed companions; attach_fuzz finds the storage one on the old code in 5 min); (2) hid.c's field() shifted by -1 for a 0-bit field (the audited one; hid_fuzz finds it in a minute); (3) hid_parse: size x count and max - min overflowed int (found by hid_fuzz, now unsigned and 64-bit); (4) the schedule code read: xHCI took an event's TRB address unaligned (4 bytes past the ring) and a buffer address not at a buffer's start (a report past the last buffer); UHCI's actual length, OHCI's current buffer pointer and EHCI's bytes-left were the controller's word, and any of them could make the copy-out overflow the caller's buffer: each is now clamped to its TD's own length; (5) read_config's buffer zeroed (a short answer left heap bytes), rumpnic's BAR range check without wrap. rumpnic's glue otherwise passes the device's words only to the NetBSD drivers (theirs to parse). Drivers build with gcc and pxx. Hour runs of both harnesses next.
- 2026-11-26: The hour of hid_fuzz found one more: an absolute axis's value minus its logical minimum overflowed int32 (both from the descriptor); now 64-bit, clamped to the int range. The crash input is in the corpus; the hour restarted on the fixed code.
- 2026-11-26: attach_fuzz (USB enumeration over a hostile device: descriptors, hubs, companions): an hour, 66.5 M runs, nothing. hid_fuzz found a second overflow (the key array's usage index: usage + value - minimum in int32), fixed in 3d1593f; its hour is running again.
- 2026-11-26: open -> done. hid_fuzz an hour on the fixed code: 21.4 M runs, nothing; attach_fuzz an hour: 66.5 M runs, nothing. Findings (all fixed, inputs in the corpora): the HID sign shift by -1, the storage companion over-read, the absolute axis and key-array overflows; descriptor walls in usb.c, usbhid, storage, ether and the host controllers.

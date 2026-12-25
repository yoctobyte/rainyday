---
id: 0217
type: bug
area: dev
prio: 60
parent: 
blocked-by:
owner:
created: 2026-12-25
summary: usbhid gave a USB disk 5 s for a command's status, then an I/O error with no retry and no word why; and fsync never flushed an nbd's cache
---

# 0217 a slow USB disk is not a failed one

Nodisx's install onto a USB disk (QEMU, xHCI, usb-storage) failed once in
three runs: "nbd0: a write of 9 sectors at 16586 failed (5)", nothing from
usbhid. The failing run shared its host with other VMs writing disk images;
the two that passed did not.

usbhid's storage.c waited 5 s for a command's status (Linux: 30 s), counted
that in wakeups instead of time (any other device's reports shortened it),
gave the write up at the first failure (Linux's sd tries again), and said
nothing. One write held for 8 s by the host gives exactly that kernel line.

Beside it: nbd.c never sent NBD_CMD_FLUSH, so fsync, sync and power off left
a USB disk's volatile cache as it was; and storage.c ignored a failed flush.

Done when: a disk that holds writes for seconds loses nothing, one that is
stuck past 30 s is reset and asked again, and a failure says its stage.

## Log

- 2026-12-25: opened.
- 2026-12-25: open -> done. waits by the clock in xhci, ehci, ohci, uhci; 30 s a stage once the disk is online; a transport failure: reset and up to 5 tries; the stage and its time said; xHCI: a not halted endpoint configured anew when the device's toggle is reset; nbd sends flushes to a server that takes them, and their errors reach fsync. tools/usbslowtest.sh (new): both cases failed before (the same line as Nodisx's), pass now on xHCI, EHCI, OHCI, UHCI, and with pxx's usbhid on xHCI. usbstoragetest PASS (xhci, ehci, ohci, uhci, CARD=1, BSIZE=4096); nbdtest ok (gcc, pxx and clang kernels). Not proven: that Nodisx's run met such a stall (its log has no usbhid line; the next one will). Not tried on a real disk.

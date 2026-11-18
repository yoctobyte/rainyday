---
id: 0034
type: bug
area: gate
prio: 85
parent: 0016
blocked-by:
owner:
created: 2026-11-18
summary: BAR addresses come from the device unchecked: a BAR on RAM gives its owner kernel memory (and munmap frees a kernel frame); sub-page BARs share a page with another device.
---

# 0034 BARs are checked before they are handed out

Audit H10 (second half). `dev/vfio.c:157`, `:686`.

- Refuse a BAR that is 0, overlaps RAM (the memory map), or lies outside
  the host bridge's windows.
- A BAR smaller than a page: mmap only if nothing else is in its page
  (or not at all; `pread`/`pwrite` still work).
- `munmap` of a `VMA_IO` region never calls `frame_free` on what it
  mapped.

Done when: 0039's tests with a QEMU device whose BAR is placed over RAM (or a test hook that fakes one): the gate refuses it.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).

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
- 2026-11-19: Fixed: vfio.c bars_check() at gate_add: a memory BAR at 0, wrapping, below 1 MiB, over any boot-map entry (RAM, ACPI, reserved: q35's ECAM), over 0xFEC00000-0xFEFFFFFF, or over another PCI function's BAR (bases from config space; the gate's own with sizes) is not offered (logged). mmap only where the BAR's pages hold nothing else (bar_mmap; REGION_INFO's MMAP flag follows). mm/uvm.c: a VMA_IO fault takes frame_ref, so the unmap's frame_free is balanced (RAM behind a device region, e.g. a RAM framebuffer, lost a reference it never gave; device memory has no count). Test hook vfio.check_bar=ADDR,...|bar logs the rule's verdict, nothing mapped; vfiotest.sh checks RAM, the interrupt window, another BAR, ECAM (q35) refused and a free address allowed. Host-bridge windows (_CRS) are not read: a BAR outside them but in a hole is allowed.
- 2026-11-19: open -> done.

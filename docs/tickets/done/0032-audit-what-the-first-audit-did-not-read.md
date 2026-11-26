---
id: 0032
type: research
area: security
prio: 40
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: ACPI's AML interpreter, ahci.c, the xHCI/EHCI schedule code, fs/event.c, sysfs, the no-MMU and Xtensa code.
---

# 0032 Audit what the first audit did not read

docs/security-audit-2026-11-18.md, "Not covered". Lower risk (firmware and own hardware are mostly
trusted) but the same kind of read: findings become tickets under 0015 or
0016.

Done when: each area read, its findings filed, and a line per area in this log.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-26: Each area read (2026-11-26), findings fixed in place: (fs/event.c) epolls nested without limit: a user's chain of ~1000 overflowed the 16 KiB kernel stack (heap corruption from uid 1000), and dup'd entries fanned out made a check 2^n polls under the lock; now Linux's EP_MAX_NESTS (4: a deeper or looping EPOLL_CTL_ADD is ELOOP, measured on Linux too) and each nested epoll is looked at once per check (user/epollnesttest.c). (sysfs) clean but for drm_uevent's message building (a size that could wrap if it ever filled: now bounded). (dev/ahci.c) a hostile disk could not reach kernel memory, but: the completion wait slept with no deadline once interrupts were on (an unkillable hang of the disk and of sync), a failed or timed-out command left the port's engine stopped (every later command hung), its error bits were never acknowledged (an INTx storm), a capacity past 2^48 sectors wrapped writes onto LBA 0, and a short read passed the bounce buffer's old bytes (another request's) on; all fixed (a deadline, a restart after errors, the bits cleared, capacity clamped, PRDBC checked, a failed port stopped and pointed at nothing). The USB schedule code: see 0038. (acpi/aml.c) recursion bounded by the stack used (8 KiB from where evaluation began; 48 methods deep was already more than the stack), RefOf a method's Name or Local no longer dangles after it returns (nodes and frames referenced are kept, emptied, until the last reference), Load from a buffer bounded by the buffer, DataTableRegion accesses only within the table (and none without one), mem_at's wrap near 2^64, the root table's length, MADT entries' lengths, find_s5's reads. (no-MMU) munmap freed every page in its range no region covered: the kernel's SRAM and others' memory (now only what the process's regions had), the relocation checks wrapped in 32 bits, the dynamic section's last entry read past it; docs now say the S3 build has no memory protection.
- 2026-11-26: open -> done. epollnesttest fails on the old kernel (a chain of 15, a 70 s fan-out) and passes on the new (gcc); in the units list. The rest of the findings were fixed in 3c19d4e (see above); the AML time budget is in 0067.

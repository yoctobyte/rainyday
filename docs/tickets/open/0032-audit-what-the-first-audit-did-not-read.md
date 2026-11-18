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

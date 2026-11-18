---
id: 0035
type: bug
area: gate
prio: 70
parent: 0016
blocked-by:
owner:
created: 2026-11-18
summary: The owner can clear INTx-disable and storm a shared line, rewrite a bridge's windows, or put the device in D3/FLR and leave its BARs at 0.
---

# 0035 Config space: the kernel keeps what is the kernel's

Audit Medium "device gate". `dev/vfio.c:612-657`.

- Command bit 10 (INTx disable) virtualised, as vfio-pci does.
- Header type other than 0 (bridges) refused at gate time.
- PM control and PCIe FLR through config space virtualised, BARs restored
  after a reset the owner causes.

Done when: 0039's tests: the owner's writes to these bits do not reach the device (or are followed by a restore), and a shared-line storm cannot be made.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).

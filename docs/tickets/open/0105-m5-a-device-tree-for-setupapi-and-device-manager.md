---
id: 0105
type: feature
area: proc
prio: 20
parent:
blocked-by:
owner:
created: 2026-12-10
summary: setupapi/cfgmgr32's device tree from the host's (sysfs): devmgmt shows an empty tree
---

# 0105 M5: a device tree for setupapi and Device Manager

Part of 0083's M5 (Wine's higher DLLs, everyday apps). From the M5 survey of
2026-12-10 (13 ReactOS programs in rulswtest's APP mode; see 0083's log).

setupapi/cfgmgr32 enumerate no devices (no PnP manager), so Device Manager shows an empty tree. The host's devices (sysfs) as a read-only device tree.

Done when: devmgmt shows the VM's devices by class.

## Log

- 2026-12-10: opened.

---
id: 0031
type: bug
area: security
prio: 40
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: ARP learning, broadcast echo, ping sockets' ICMP types, MSS 0, put_name over-read, netlink IFNAME, device-trusted lengths, kmalloc size wrap, mq_timedsend leak, loop name, uinput null, IPC seq wrap, MAP_FIXED_NOREPLACE.
---

# 0031 The audit's low-severity list

The Low list of docs/security-audit-2026-11-18.md, and the Medium items no other child takes (SysV
semaphore `seq` wrap, `ipc.c:636`). Small, independent; do them in
passing, or split one out when it grows. Tick them off in the log.

Done when: each item fixed or rejected with a reason, in the log.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).

---
id: 0111
type: bug
area: proc
prio: 30
parent: 0083
blocked-by:
owner:
created: 2026-12-11
summary: 
---

# 0111 spoolsv.exe dies at start under APPSTART (unhandled exception, garbage RIP)

What and why.

Done when: 

## Log

- 2026-12-11: opened.
- 2026-12-11: Seen in every APPSTART=1 run while working on 0105 (pid 97, 101, 103, 95), and before 0105's changes too: 'Unhandled exception c0000005 at FFFFFFFFFFFFFFFF', RIP 0x14000a849 (mid-instruction in spoolsv.exe's code, so a bad jump), RBP 0, then hard error 0xd0000144. NOT's hard-error line now names the process. The printer spooler is not needed by anything tested yet.

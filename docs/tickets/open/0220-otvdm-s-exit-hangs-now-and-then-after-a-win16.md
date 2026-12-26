---
id: 0220
type: bug
area: proc
prio: 30
parent: 0200
blocked-by:
owner:
created: 2026-12-26
summary: otvdm's call_exit thread's exit() and an exiting task thread holding the loader lock: otvdm sometimes never ends after a Win16 program WinExec'd a 32-bit one (apps-check win16exec, 0218)
---

# 0220 otvdm's exit hangs now and then after a Win16 program started a 32-bit one

What and why.

Done when: 

## Log

- 2026-12-26: opened.

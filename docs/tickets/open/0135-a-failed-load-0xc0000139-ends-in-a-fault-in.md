---
id: 0135
type: bug
area: proc
prio: 35
parent: 0083
blocked-by:
owner:
created: 2026-12-12
summary: missing import -> hard error 0xc0000139, then 0xc0000005 at ntdll+0x46633 (RtlVirtualUnwind reading through Rsp); the process should end with the status
---

# 0135 A failed load (0xc0000139) ends in a fault in RtlVirtualUnwind, not with its status

Seen in 0133: curl.exe and aria2c.exe each imported an export nobody had. NOT logged "hard error 0xc0000139
(curl.exe)", then "unhandled exception 0xc0000005 at ntdll.dll+0x46633: the process ends", and the status was 5.
0x46633 is in RtlVirtualUnwind (the 56ca095 gcc ntdll): `mov (%rcx),%r10` with rcx = the context's Rsp, a saved
register read from the stack. Guess: the loader's failure is raised, and the unwind walks past
LdrInitializeThunk into the first frame peload builds (Rsp = ctx - 0x28, no return address, no unwind
information that ends the walk). Windows ends such a process with the status (0xc0000139) and no fault.

Done when: a program with a missing import ends with 0xc0000139 as its status, without the fault (a test: a
small exe importing a name that does not exist).

## Log

- 2026-12-12: opened.

---
id: 0084
type: research
area: proc
prio: 10
parent:
blocked-by: 0083
owner:
created: 2026-12-06
summary: Parked (owner, not scheduled): NNT, "Not NT": the userland NT server (NT 3.51 style) that RULSW forwards to.
---

# 0084 NNT (Not NT): the userland NT server behind RULSW

What and why.

Done when: 

A separate project from RULSW (0083), by the owner's word (2026-12-06):
**RULSW is the kernel side, NNT the userland side.** The kernel only
recognises PE processes and forwards their NT system calls as messages;
NNT is a userland server (like Rainyday's userland drivers, and like NT
3.51's csrss) that implements them: object namespace, handles, registry,
tokens, completion ports, and win32k (windows, GDI, input) behind a
display server. ntdll and win32u talk to it through RULSW; above them
ReactOS's or Wine's DLLs (forked and patched freely; built with gcc or
their own compiler; pxx later).

Parked: not to be started without the owner's go.

Done when (if picked up): a console PE program runs with its NT calls
served by NNT through RULSW's forwarding.

## Log

- 2026-12-06: opened.
- 2026-12-06: split from 0083 by the owner: RULSW the kernel (forwards), NNT the userland server. Parked.

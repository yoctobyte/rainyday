---
id: 0084
type: research
area: proc
prio: 10
parent:
blocked-by: 0083
owner:
created: 2026-12-06
summary: Parked (owner, not scheduled): NNT, "Not NT": what Windows runs in its kernel, moved to a userland server. Above all the GUI (win32k: window manager, GDI drawing, input, message queues), plus the NT bookkeeping (handles, object namespace, registry, tokens). RULSW (0083) forwards the calls to it.
---

# 0084 NNT (Not NT): the userland NT server behind RULSW

**In one line: NNT is what Windows runs in its kernel, moved out to a
userland server.** Since NT4 Windows runs its GUI inside the kernel
(win32k.sys: the window manager, GDI drawing, keyboard and mouse input,
message queues); NT 3.51 had it in a user process (csrss). NNT goes back
to that, and also holds the NT bookkeeping Rainyday's kernel has no
reason to know: handles and the object namespace, the registry, security
tokens. RULSW (0083) is the doorway that forwards Windows programs'
calls here; NNT is the room.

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
- 2026-12-06: summary rewritten with the owner: RULSW the doorway (kernel), NNT the room (userland).

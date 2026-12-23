---
id: 0195
type: umbrella
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-23
summary: App round 6: Node.js 16 (libuv's completion-port I/O: HTTP on loopback, a child's pipe; a worker thread; ETW and locale calls through notext.dll)
---

# 0195 App round 6: Node.js

What and why: round 5 (0193) found Go's completion-port wait a stub in ReactOS. libuv, under Node, does all its I/O through completion ports, sockets and pipes alike, and its threads through a pool: the next place for gaps. Node 16.20.2 is the last release built for Windows 8.1.

Done when: apps-check node passes (user/apps/nodehello.js: a file, sha256, zlib, a timer, HTTP server and client on loopback, a worker thread, a child process).

## Log

- 2026-12-23: Number 0195 (0194 left for the kernel session, told rainyday and rainyday-2). Node imports six calls ReactOS lacks; ConvertInterfaceLuidToNameW was in notext already, the five others now too: EventRegister, EventUnregister, EventWriteTransfer (no event tracing), ConvertInterfaceIndexToLuid (no LUID known), ResolveLocaleName (by ReactOS's own locale calls). not/UPSTREAM.md now names every notext export (13 were missing; upstream-check: an override by its function's name).
- 2026-12-23: apps-check node PASS (seven 20261223-185250-e948): all of nodehello. NOT gained on the way: the NUL device; FileAllInformation (libuv's stat); NtOpenThread; console GetTitle without a console; AFD SUPER_CONNECT and SUPER_ACCEPT (ConnectEx, AcceptEx); completion ports for pipes, and overlapped pipe I/O's APCs (never queued before); job objects, minimal (taken, KILL_ON_JOB_CLOSE not enforced: open); FileAccessInformation and FileModeInformation on pipes, FileModeInformation on files. Node's Windows 8.1 check: its NODE_SKIP_PLATFORM_CHECK (NOT keeps ReactOS's version).
- 2026-12-23: Job objects: KILL_ON_JOB_CLOSE now enforced (a shared record per job: its processes NOT made, the flag from the basic or extended limits; the last handle's close, the owner's end too, ends them); user/ntjob.c in the suite checks it. Other job limits: taken, not enforced.
- 2026-12-23: Full regression (seven 20261223-185730-1b02): suite PASS and all 22 apps-check cases PASS, node included; the suite with ntjob PASS (e2fd).
- 2026-12-23: working -> done. Node.js 16 passes whole (file, sha256, zlib, timer, http, worker, child); open beside it: job limits other than KILL_ON_JOB_CLOSE.

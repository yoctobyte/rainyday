---
id: 0232
type: bug
area: proc
prio: 3
parent: 0083
blocked-by:
owner:
created: 2026-12-28
summary: Firefox 153 ESR: imports resolve; its main process ends on a delay load
---

# 0232 Firefox 153 ESR under NOT

What and why.

Done when: 

## Log

- 2026-12-28: opened.
- 2026-12-28: 12-28: apps-check firefox (153.9 ESR headless, a page to a PNG). Fixed on the way: impfix's API sets (mozglue's Windows 7 sets), not-winrt's cryptbase.dll and ktmw32.dll, notext's 21 calls plus CM_Register_Notification, NtSetSecurityObject, ConsolepAttach. Now (job 20261228-073112-064e) the main process ends with 0xc06d007e (a delay load's module not found) at kernel32+0x7309, stack xul+0x96b8510, +0x2cecdd2: all 36 DLLs xul.dll delay-loads exist, so a dependency of one. NOT_TRACE=exception now names a delay load's DLL; ReactOS 0082 maps the WinRT sets (two of them delay-loaded by xul) to combase. Next: a run with both (the next tree build).

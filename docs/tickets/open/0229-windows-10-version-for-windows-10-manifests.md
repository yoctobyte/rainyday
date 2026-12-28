---
id: 0229
type: bug
area: proc
prio: 3
parent: 0200
blocked-by:
owner:
created: 2026-12-28
summary: Programs whose manifest supports Windows 10 told Windows 10, as Windows does: Far, Notepad++ fail then
---

# 0229 Windows 10 version for Windows 10 manifests

What and why.

Done when: 

## Log

- 2026-12-28: opened.
- 2026-12-28: peload.c says_windows10 (NOT_WINVER=manifest): the image's Windows 10 compatibility GUID -> 10.0.19045. Default-on, the full apps-check (jobs a087/204c/f85e, sys-ab): notepad3 PASS, but far and far32 fail (its Windows 10 path: VT sequences OSC 7/9;9 and DA queries written raw, its viewer not drawn; SystemParametersInfo 0x59, csr server 2 call 552 not implemented), notepadpp and nppinst32 fail ('Exception On WM_CREATE'). So opt-in for now (apps-check winver=manifest: notepad3). To make it the default: Far's VT console mode (ENABLE_VIRTUAL_TERMINAL_PROCESSING + the queries' replies), Notepad++'s Windows 10 WM_CREATE path found.

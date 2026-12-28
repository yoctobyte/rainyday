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
- 2026-12-28: 0079 (shcore GetDpiForMonitor: was a spec stub, S_OK with x, y unwritten) on sys-ac: the stub warnings gone, Notepad++ still 'Unlisted exception' on WM_CREATE (job 77e8). Next suspect, 0080: uxtheme's named exports (0013's @ entries) were auto-numbered 98..114, so GetProcAddress(uxtheme, 104/106) - Windows 10's RefreshImmersiveColorPolicyState / GetIsImmersiveColorUsingHighContrast, which dark mode code fetches by ordinal on build >= 17763 - returned GetBufferedPaintBits / GetBufferedPaintTargetDC; numbered from 200 now. Patch check note: not/reactos/*.patch and 2f40c31/*.patch merge by name (ros-system32.sh), check both.
- 2026-12-28: 12-28: ReactOS 0080 (uxtheme's named exports off Windows 10's ordinals 104/106) is not the cause: on sys-ad (through 0080) with NOT_WINVER=manifest Notepad++ still shows no window and Far's viewer is still not drawn (job 20261228-061552-4808). Windows 10 stays opt-in (manifest).

---
id: 0161
type: umbrella
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-17
summary: App round 4 (poke 12-17): new kinds: a scripting runtime (Python 3.12 embeddable), a developer toolchain (w64devkit: gcc, make, busybox-w32), OpenGL through Mesa (SDL's opengl renderer, then a real program); freely licensed, fetched with their digests, each in apps-check
---

# 0161 App round 4: Python, a toolchain, OpenGL

What and why.

Done when: 

## Log

- 2026-12-17: opened.
- 2026-12-17: 12-17, picked (poke: go ahead with round 4; the owner named none): new kinds beyond rounds 1-3. Python 3.12.10's embeddable build (python.org, its .asc good: Steve Dower's release key 7ED10B6531D7C8E1BC296021FC624643487034E5) running user/apps/pyhello.py; w64devkit 2.12.1 (GitHub's digest agrees; its C toolchain only, 170 MB of its 750: tools/apps-fetch.sh) building user/apps/cc with make and gcc and running the result; OpenGL from the program itself: SDL's opengl renderer on Mesa's WGL in sdlrender-check. What Python and the tools needed so far: api-ms-win-core-path-l1-1-0.dll (Wine 11's PathCch*, kernelbase's path.c section as it is, built by not-winrt.sh); in notext AddDllDirectory/RemoveDllDirectory (a list; LoadLibraryExW's LOAD_LIBRARY_SEARCH_USER_DIRS not taking it yet: ReactOS's searches as before), CopyFile2, PssCaptureSnapshot/Query/Free (process information only), SetWaitableTimerEx, GetIfTable2Ex and ConvertInterfaceLuidToNameW (as Windows without an IP stack to list), msvcrt's _time32, and an override of ReactOS's raising stub CreateWaitableTimerExW; NtQueryInformationFile FileAccessInformation (8) and FileIdInformation (0x3b); csr ConsolepGetSelectionInfo (none). impfix's DLL cache was 48 names, _vista siblings included: CPython's run filled it and its iphlpapi imports went unfixed (_socket: error 127); now 512, and a full cache said once.

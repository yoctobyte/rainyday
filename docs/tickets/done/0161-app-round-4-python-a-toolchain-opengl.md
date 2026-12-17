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

What and why: rounds 1-3 covered desktop apps, media and games. Round 4 adds three new kinds: a scripting runtime, a developer toolchain that starts many processes, and OpenGL.

Done when: apps-check python and w64devkit pass (pyhello's seven steps; make building cchello, which then runs), and sdlrender-check passes its OpenGL run.

## Log

- 2026-12-17: opened.
- 2026-12-17: 12-17, picked (poke: go ahead with round 4; the owner named none): new kinds beyond rounds 1-3. Python 3.12.10's embeddable build (python.org, its .asc good: Steve Dower's release key 7ED10B6531D7C8E1BC296021FC624643487034E5) running user/apps/pyhello.py; w64devkit 2.12.1 (GitHub's digest agrees; its C toolchain only, 170 MB of its 750: tools/apps-fetch.sh) building user/apps/cc with make and gcc and running the result; OpenGL from the program itself: SDL's opengl renderer on Mesa's WGL in sdlrender-check. What Python and the tools needed so far: api-ms-win-core-path-l1-1-0.dll (Wine 11's PathCch*, kernelbase's path.c section as it is, built by not-winrt.sh); in notext AddDllDirectory/RemoveDllDirectory (a list; LoadLibraryExW's LOAD_LIBRARY_SEARCH_USER_DIRS not taking it yet: ReactOS's searches as before), CopyFile2, PssCaptureSnapshot/Query/Free (process information only), SetWaitableTimerEx, GetIfTable2Ex and ConvertInterfaceLuidToNameW (as Windows without an IP stack to list), msvcrt's _time32, and an override of ReactOS's raising stub CreateWaitableTimerExW; NtQueryInformationFile FileAccessInformation (8) and FileIdInformation (0x3b); csr ConsolepGetSelectionInfo (none). impfix's DLL cache was 48 names, _vista siblings included: CPython's run filled it and its iphlpapi imports went unfixed (_socket: error 127); now 512, and a full cache said once.
- 2026-12-17: python and w64devkit PASS (khead7 ad82dd9, main suite PASS). Fixes, in order:
  - Python's files step: ReactOS's SDDL lacked the OW SID (ERROR_INVALID_ACL); fixed by patch 0035 (advapi32).
  - The subprocess step: the attribute-list functions are notext overrides now (Wine's layout). ReactOS's CreateProcess takes EXTENDED_STARTUPINFO_PRESENT as it is. With CreateProcessW/A overrides too, make and busybox overflowed their 2 MB stacks right after NtGdiInit; without them they run (bisected; most likely notext's own CreateProcess call bound back to the override, not confirmed). Removed.
  - The size check: pyhello now writes bytes (text mode's \r\n gave 1400, not 1300).
  - make: NtCreateSection on a file without MZ returns STATUS_INVALID_IMAGE_NOT_MZ, as Windows does, so kernel32 runs make's .bat recipes through cmd.exe. Before, it gave error 193.
  - The trim keeps all of include/, not just *.h (stdio.h includes swprintf.inl); 180 MB.
  - w64devkit's own sh.exe still crashes (0162); make runs its recipes through cmd.
  - Left: NtQueryInformationFile class 0xe (FilePositionInformation) on a pipe, logged by Python, harmless here.
- 2026-12-17: a real OpenGL program: Teeworlds 0.7.5 win64 (zlib; data CC-BY-SA-3.0; its SHA-256 the same as WinGet's; Neverball's Windows build is 32-bit only). apps-check teeworlds PASS: SDL2's window and GL context on Mesa's WGL, its first-run language menu drawn (text, flags, cursor), checked by the new `white` colour class. Not yet compared with a reference render:
  - a dark strip behind the menu's first row;
  - the background in visible bands of colour, where a smooth gradient is expected.
  Either could be Mesa or NOT's present path.
- 2026-12-18: Done: python, w64devkit and teeworlds in apps.list, sdlrender-check's OpenGL run, all PASS in one batch on ad82dd9 (with 0162's fiber patch). The Teeworlds gradient bands and the strip are left unexplained, noted above.
- 2026-12-18: open -> done. round 4 complete

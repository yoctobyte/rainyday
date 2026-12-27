---
id: 0221
type: bug
area: proc
prio: 40
parent: 0200
blocked-by:
owner:
created: 2026-12-26
summary: Audacity 3.7.3's 32-bit build crashes in wxWidgets (wxmsw313u_core+0x130a72) after its first windows; its 64-bit one runs (apps-check audacity). Fixed on the way: ReactOS 0070/0071, a process's own handle, a pipe's name, five GDI calls, ScrollBar's 32-bit procedure
---

# 0221 Audacity 32-bit crashes in wxWidgets' core

What and why.

Done when: 

## Log

- 2026-12-26: opened.
- 2026-12-26: 12-26: the crash: a NULL read at wxmsw313u_core+0x130a72 (called from core+0x453edb, wxbase+0x100dc1, Audacity.exe+0x41ad7f), after a window's WM_SIZE 400x485 and WM_MOVE (job b1b9, NOT_TRACE=NtUser,NtGdi,result). The 45 calls before it all answer as expected: GetDC, NtGdiHfontCreate, GetTextExtent, GetCharABCWidthsW (fl 1), ReleaseDC, in a text-measuring loop. The 64-bit build runs the same code. Next: wxWidgets 3.1.3's symbols (Audacity's build: vc_custom) or a debugger's look at what was NULL; compare its calls with the 64-bit run's at the same place.
- 2026-12-26: 12-26: the 64-bit run at the same place (347f) measures other strings (23, 22 chars, from 'R'), then reads its DC's font (GetDCObject, ExtGetObjectW 0x68): the 32-bit one measures 4-6 char strings ('1'..'%', '-'..'%', '9'..'%') and crashes after the third: another code path, no wrong answer of NOT's seen. Parked.
- 2026-12-27: 12-27: The crash (wxmsw313u_core+0x130a72) is a wxGraphicsPath method (AllocExclusive, then m_refData's virtual: NULL): no graphics renderer. The i386 tree has no gdiplus.dll at all: it failed to link (fmax, fmaxf, fmin undefined: clang-cl calls them on i386, inlines them on amd64), as did d3dx9_24..43. 0075 gives them in msvcrtex for i386; sys32-v building.
- 2026-12-27: sys32-v (with 0075: gdiplus.dll and d3dx9_* now built for i386): apps-check audacity32, vlc32, putty32 PASS; WOW32 suite PASS (jobs 20261227-060533-c08f, -060536-69a2). audacity32 back in the default list.
- 2026-12-27: open -> done. 32-bit Audacity runs: the missing 32-bit gdiplus.dll was the cause, ReactOS 0075

---
id: 0112
type: bug
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-11
summary: Notepad++ 8.7.5 crashed after making its window: comctl32's GetWindowSubclass wrote a NULL ref, cascading faults; fixed (ReactOS 0016, shlwapi, GetUpdateRgn)
---

# 0112 Notepad++ 8.7.5 crashes after making its window: messages recurse until the stack overflows (0106)

What and why.

Done when: 

## Log

- 2026-12-11: opened.
- 2026-12-11: From 0106's acceptance set (tools/apps-check.sh notepadpp). It now loads: missing exports added (not/reactos/0010-0014) and PNG icons from resources (0015). Its window 'new 1 - Notepad++' is made (black so far), then the main thread's stack overflows: 'stack overflow: a fault at 0x7f7decc07000, below its reserve'. The stack shows notepad++ frames +0x12bdb0/+0x12bf3f/+0x58faa4 between ntdll frames +0x56df6/+0x59c44 (callbacks), so messages recurse. Then an access violation at notepad++.exe+0x99d60, a std::vector search through a garbage object. Also asked for: SystemParametersInfo 0x1020 (now answered) and NtUserLockWindowUpdate (now there). hello.txt is not opened yet (title 'new 1').
- 2026-12-11: Not a message recursion: the first fault comes first, and a cascade of the same fault overflows the stack. Two causes. (1) comctl32's GetWindowSubclass wrote *pdwRef unchecked; Notepad++ passes NULL in its dialogs' WM_INITDIALOG, as Windows and current Wine allow. Patch not/reactos/0016. (2) Opening a file, AssocQueryString('.txt') went through the patched shell32's CQueryAssociations::GetCommand into shlwapi's QuerySourceCreateFromKey. The tree has it (querysrc.cpp), but the ISO's shlwapi has only a stub, which raises, and Notepad++ then failed on a bad buffer (loadBufferIntoView). tools/ros-build.sh now builds shlwapi, with its imports shcore and kernelbase_ros (by path: a new 'files' list), from the same tree as shell32. Like the patched shell32, they need the patched kernel32 (condition variables), so rulswtest takes them only with APPWINRT; not-bundle takes them all. Found with two new tools. With APPS_TRACE (NOT verbose), NOT prints each exception's registers, and at the first two the whole stack, the registers and the module list. tools/unwind.py then walks that stack back through the modules' .pdata unwind data, as RtlVirtualUnwind does. Also NtUserGetUpdateRgn (41 calls). apps-check expects the title '*hello.txt - Notepad++' (it shows the whole path). Notepad++: PASS, hello.txt open, menus, toolbar and text drawn. Its tab bar and status bar are black, as in 0115; DefWindowProc's WM_PRINT (0x317) is not done yet.
- 2026-12-11: open -> done. opens hello.txt: GetWindowSubclass NULL ref (0016); shlwapi from shell32's tree; GetUpdateRgn

---
id: 0234
type: bug
area: dev
prio: 3
parent: 0152
blocked-by:
owner:
created: 2026-12-29
summary: KeePassXC 2.8 (Qt 6.11): Qt finds no platform plugin in its platforms folder, though the folder lists right
---

# 0234 KeePassXC's Qt finds no platform plugin

What and why.

Done when: 

## Log

- 2026-12-29: opened.
- 2026-12-29: 12-29: KeePassXC 2.8.0 loads (impfix's API sets, the WinRT forwarders, icuuc.dll, d3d12, NtLockVirtualMemory), then Qt 6.11.2 says Could not find the Qt platform plugin "windows" and exits, no window. QT_DEBUG_PLUGINS=1 (apps-check APPS_PRE): 'checking directory path C:/apps/keepassxc/platforms ...' and no 'looking at' line. NOT_TRACE=open: the folder is listed (class 2, "*": 1 entry, then 2: '.', '..', qwindows.dll), no third query, qwindows.dll never opened nor its attributes asked. QT_ENABLE_REGEXP_JIT=0: the same. user/ntfind (in the suite now) lists a folder as Qt 6 does (FindExInfoBasic, LARGE_FETCH) and gets all three names right, to ERROR_NO_MORE_FILES. Qt 6.11's QFactoryLoader: QDirListing(path, {"*.dll"}, FilesOnly|ResolveSymlinks); its filters: empty name, the name filter, '.'/'..', hidden, broken symlinks, ExcludeOther. So qwindows.dll reaches Qt and a filter drops it, or Qt stops iterating before it. Next: a probe that calls Qt6Core itself (QDirListing / QDir::entryList on the folder, through a tiny C++ program linked to KeePassXC's Qt6Core) to see what it returns; or read qfilesystemmetadata_p.h / qdirlisting.h (FilesOnly's flags).
- 2026-12-29: 12-29: Audacity 4.0.2 (Qt 6.10.1), past 0235 on sys-af, stops the same way: Could not find the Qt platform plugin "windows" in "". So both Qt 6 programs (6.10, 6.11) hit it; Qt 5 programs (DB Browser) do not.
- 2026-12-29: 12-29: cause found. Qt 6.10/6.11's QFileSystemIterator sets onlyDirs = flags.testAnyFlags(DirsOnly); DirsOnly and FilesOnly share ExcludeOther, so a files-only listing (QFactoryLoader's plugin scan) calls FindFirstFileExW with FindExSearchLimitToDirectories. On Windows that is a hint its file systems ignore (files come back); ReactOS's FindNextFileW dropped every file, so Qt saw '.', '..' and the end. Patch 0084: FindNextFileW keeps all entries. ntfind gains a 'dirs hint' listing (a.dll expected). Tree sys-ag (through 0084) to build; ntfind's new line fails on older trees: seven-run's default moves to sys-ag with it.
- 2026-12-29: 12-29: on sys-ag (0084), job 20261229-151303-feb3: Qt now finds qwindows.dll ('could not load ... even though it was found'); KeePassXC and Audacity 4 stop at hard error 0xc0000139, GetDpiForWindow in USER32.dll. impfix, run by hand on qwindows.dll against sys-ag's system32, moves it to user32_vista (and 4 more, to shcore and combase), so NOT does not apply it at run time for this LoadLibrary'd plugin: a NOT_V run looks at why. DB Browser and Notepad++ pass on sys-ag.
- 2026-12-29: 12-29: GetDpiForWindow cause: impfix sends it to user32_vista.dll, but apps-check's runs (rulswtest APP) stage only the program's DLLs and what they import, and nothing imports user32_vista.dll, so it was not in system32 and impfix left the import (NOT_TRACE=impfix, new: qwindows.dll got 33 others). ntlate (new: a DLL loaded late, importing GetDpiForWindow, at its base and relocated) failed the same in an APP run. Fix: APP mode stages impfix's targets (the _vista DLLs, its API-set hosts). The full suite stages all of system32, so programs outside apps-check were not affected.
- 2026-12-29: 12-29: KeePassXC PASSES apps-check on sys-ag (job 20261229-180146-708c: its window found) after: rulswtest APP staging impfix's targets (user32_vista: GetDpiForWindow), notext's SetFileInformationByHandle and GetProcessGroupAffinity (ReactOS's stubs raised 0x80000100), and gl=1 for Qt's GPU probe (d3d9 by wined3d needs a GL). Its window is drawn all black: ucrtbase's lround (and rint, nearbyint, llrint, llround) are stubs that return nothing; ReactOS patch 0085 makes them real (tree sys-ah building). Audacity 4 still faults in QGuiApplicationPrivate::init (a write into a read-only anonymous region, likely an image's; registers in the report inconsistent): next.
- 2026-12-29: 12-29: Audacity 4's crash found: a C++ exception (after the WinRT UISettings lookup fails) unwinds through Qt6Gui.dll, whose QGuiApplicationPrivate::init has chained unwind info (entries 0x98e8b, 0x98e8f: flag CHAININFO). ReactOS's RtlVirtualUnwind took the language handler from the first unwind info's slot, which in a chained one is a RUNTIME_FUNCTION, and called its BeginAddress: the crash was ntdll's handler call (ntdll+0x3db40, call *0x30(%r9)) landing mid-function (r11 the dispatcher's, the write into ntdll's .rdata). Patch 0086: the last unwind info's handler, as Wine. ntfind (rename by handle, groups) and ntlate both right on sys-ag (job 20261229-180558-0a05). Tree sys-ah (0085, 0086) building.
- 2026-12-29: 12-29 job b9fb (sys-ah: 0085, 0086): KeePassXC PASS, no stub calls left (lround and the rest from 0085), but its window is still all black (808x626, one colour). Audacity 4 is past the Qt6Gui unwind crash (0086 right); it now ends on an uncaught C++ exception, 0xe06d7363 from qwindows.dll, after RoGetActivationFactory(Windows.UI.ViewManagement.UISettings) gave REGDB_E_CLASSNOTREG. KeePassXC's Qt 6.11.2 catches it, Audacity's 6.10.1 does not. Both qwindows ask only for IUISettings and IUISettings3, so notext.dll now has the class (aa9a6645, ntwinrt test).

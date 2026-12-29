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

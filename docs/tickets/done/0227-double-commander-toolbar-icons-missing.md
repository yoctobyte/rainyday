---
id: 0227
type: bug
area: proc
prio: 20
parent: 0200
blocked-by:
owner:
created: 2026-12-27
summary: Double Commander's toolbar draws no icons (both bitnesses): its icon theme reads index.theme, checks icon-theme.zip, then never opens icon-theme.cache, lists a theme folder or opens a PNG
---

# 0227 Double Commander toolbar icons missing

What and why.

Done when: 

## Log

- 2026-12-27: opened.
- 2026-12-27: Found with NOT_TRACE=open (now logs opens, attribute queries and listings): pixmaps/dctheme exists, index.theme is read (TIniFileEx), FindFirst gives icon-theme.cache's and dctheme's times (1 entry each, status 0), icon-theme.zip is missing (as shipped). After that, the toolbar's names (cm_refresh...) are only checked as bare paths. Even with the folder's time set to the cache's (job 17c8), the cache is never opened. Source: src/platform/uicontheme.pas (v1.2.13 = master) lists each folder lazily in LookupIcon, so FDirectories looks empty or LookupIcon is never reached. Next: read uDCIconTheme.pas (TDCIconTheme, the zip check) and the rest of upixmapmanager.pas (LoadIconThemeBitmapLocked); or watch NtReadFile on index.theme (a short read would leave Directories empty).
- 2026-12-27: Not a short read: index.theme (3873 bytes) is read in three growing reads into one buffer (+0x400, +0xC00: 1 KiB, 2 KiB, then the rest), the file closed, then icon-theme.zip checked (job 24a8).
- 2026-12-27: Cause found: ReactOS's FindFirstFileExW refuses every flag but FIND_FIRST_EX_CASE_SENSITIVE; Double Commander passes FIND_FIRST_EX_LARGE_FETCH, so no folder lists at all: the icon theme's folders (no PNG is ever found) and the file panels too (C:\\apps\\doublecmd showed only [..]). ReactOS 0077 takes LARGE_FETCH and ON_DISK_ENTRIES_ONLY as hints; trees sys-aa / sys32-x building (jobs 7aaa, cf0b).
- 2026-12-27: Fixed by ReactOS 0077 (job 5e2b, trees sys-aa / sys32-x): both bitnesses list their folders, 307 theme PNGs opened, the toolbar drawn with its icons, the panels with their files; rulswtest PASS on sys-aa (7650). sys-aa the default.
- 2026-12-27: open -> done. ReactOS 0077: FindFirstFileEx's hint flags accepted

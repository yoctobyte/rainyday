---
id: 0154
type: bug
area: proc
prio: 40
parent: 0152
blocked-by:
owner:
created: 2026-12-16
summary: "WinMerge's Dutch menu bar under NOT: the items between Bestand and Venster are garbled, differently each run (four in one run, three in another), while Bestand and Venster are right: menu text from freed or wrong memory?"
---

# 0154 WinMerge's menu labels garbled

What and why.

Done when: 

## Log

- 2026-12-16: opened.
- 2026-12-16: 12-16, seen in apps-check winmerge (0152) twice: run 1 'pßT§ê?', 'Àn', 'p?¥ê?', '?rS§ê?'; run 2 'ð¯Ĥ'µ?', '?Ýö?µ?', 'ºûĤ'µ?'. The dialogs' Dutch text (the file dialog, the line-ending question) is right, so the font and the resources are fine; only the menu bar. WinMerge sets its menu labels at run time from its translations (.po), so NOT's menu item text (win32k's menus, NNT M4: owner 12-07) is the suspect: a string kept by pointer and not copied?

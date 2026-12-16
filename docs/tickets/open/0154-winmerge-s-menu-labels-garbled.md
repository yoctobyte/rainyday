---
id: 0154
type: bug
area: proc
prio: 20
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
- 2026-12-16: 12-16, narrowed: not NOT's menus. NOT_TRACE=menutext (new: each item's text as NtUserThunkedMenuItemInfo sets it) shows WinMerge setting the right Dutch labels on its menu bars (Help, Venster, Plugins, Gereedschap, Samenvoegen, Beeld, Bewerken, Bestand: last to first). NOT's own bar drawing (nt_win.c item_label) is never called for WinMerge: its menu bar is its own, a toolbar that reads the labels back (GetMenuString / GetMenuItemInfo: ReactOS user32 from the shared heap). user/ntmenutext.c (new, in rulswtest's suite) does what WinMerge does (8 items, relabelled last to first with the same mask) and reads each back both ways: all right. So the garbling is in drawing the toolbar's text: ReactOS's comctl32 toolbar (a button's iString as a string pointer, comctl32 6's way) or uxtheme's text drawing, both ReactOS's (layer 4). Left open at low priority: one program's own menu bar; next would be a toolbar probe with iString pointers.

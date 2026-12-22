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
- 2026-12-17: 12-17: NOT ruled out further, and left at low priority. WinMerge's MenuBar.cpp (its source): labels read with GetMenuItemInfo(MIIM_TYPE | MIIM_STATE | MIIM_SUBMENU) into 256 chars, padded with spaces, added as TB_ADDBUTTONS string pointers from a temporary vector, drawn by comctl32's default (custom draw only sets colours); rebuilt on each menu change. user/ntmenutext.c now also reads MIIM_TYPE that way: right. user/nttoolbar.c (new, in the suite): a list toolbar of the 8 Dutch labels from an overwritten scratch buffer, then deleted and re-added twice from freed heap strings, read back with TB_GETBUTTONTEXT and drawn: right on comctl32 5 and 6 (by hand, with a manifest), pictures clean. Seen in passing: ReactOS comctl32's TOOLBAR_ButtonHasString tests HIWORD(iString), not IS_INTRESOURCE (Wine's fix), so a label copy at an address with bits 16-31 zero would be taken for an index; under NOT none of 2000 small heap blocks had that, so probably not this. The suite now carries comctl32, imm32, uxtheme and the common-controls assemblies (the default activation context points comctl32 at winsxs); ntwin's GetGuiResources now counts a brush of its own, as the incidental GDI objects went with comctl32 there. Next, if picked up: WinMerge under NOT_TRACE of TB_* messages to its menu bar.
- 2026-12-22: fixed. NOT_TRACE=text (new: each ExtTextOutW's and batched text-out's characters) showed the bad labels as the bytes of a heap pointer, one per character. A diagnostic comctl32 (set_string_index and the draw's text logged) showed the copy made right at TB_ADDBUTTONSW, then for most buttons a delete (copy freed) and an ANSI insert from that freed pointer: MFC's CToolBar::_SetButton, which compares TB_GETBUTTON's result with the button it wants by memcmp and on a difference deletes and inserts. ReactOS's TOOLBAR_GetButton cleared bReserved[0..1] only; on 64-bit the field is 6 bytes, so 4 bytes of stack garbage made equal buttons differ. ReactOS patch 0039 zeroes all of it. WinMerge's menu bar now reads Bestand, Bewerken, Beeld, Gereedschap, Plugins, Venster, Help (trace and picture), apps-check winmerge PASS.

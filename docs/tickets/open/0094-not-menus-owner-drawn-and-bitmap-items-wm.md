---
id: 0094
type: feature
area: proc
prio: 40
parent: 
blocked-by:
owner:
created: 2026-12-10
summary: NOT's menus draw text items only: owner-drawn items (WM_MEASUREITEM, WM_DRAWITEM with a DC on the popup), bitmap items (hbmpItem, MFT_BITMAP, HBMMENU_*) and WM_ENTERIDLE are missing (split from 0091)
---

# 0094 NOT menus: owner-drawn and bitmap items, WM_ENTERIDLE

NOT's win32k lays out and paints menus itself (not/nt_win.c: popup_layout,
popup_paint, bar_paint). Programs that draw their own items or show icons
in menus need:

- MFT_OWNERDRAW: WM_MEASUREITEM to the owner when the popup is laid out
  (its size per item), WM_DRAWITEM (ODT_MENU, the item's state, a DC on
  the popup window) when painted. Both are calls into the program, so the
  layout and the paint become steps of the menu loop (ml_go), as its
  WM_INITMENUPOPUP is.
- Bitmap items: MIIM_BITMAP's hbmpItem drawn beside the text, MFT_BITMAP
  items (the bitmap as the item), the HBMMENU_* stock ones (the MDI
  system menu's, close/minimize/restore on the bar).
- WM_ENTERIDLE (MSGF_MENU) to the owner when the loop waits.

0091 did WM_ENTERMENULOOP/EXITMENULOOP, WM_MENUSELECT, Alt alone and F10.

Done when: an ntmenu test with an owner-drawn item (measured, drawn, its
pixels seen in the popup's image) and a bitmap item passes in rulswtest.

## Log

- 2026-12-10: opened.

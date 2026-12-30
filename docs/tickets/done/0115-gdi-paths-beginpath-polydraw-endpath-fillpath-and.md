---
id: 0115
type: bug
area: proc
prio: 50
parent: 0083
blocked-by:
owner:
created: 2026-12-11
summary: GDI paths (BeginPath, PolyDraw, EndPath, FillPath) and DefWindowProc's WM_PRINT; SumatraPDF's and Notepad++'s black menu, tab and status bands
---

# 0115 GDI paths (BeginPath, PolyDraw, EndPath, FillPath) and SumatraPDF's black menu band (0113)

What and why.

Done when: 

## Log

- 2026-12-11: opened.
- 2026-12-11: SumatraPDF 3.5.2 (tools/apps-check.sh sumatrapdf) renders its page, but NOT lacks NtGdiBeginPath, NtGdiPolyDraw, NtGdiEndPath and NtGdiFillPath (19/13/6/6 calls at start). A black band covers its menu bar and the title's text (picture: CACHE/shot/sumatrapdf). Next: check whether the band is the menu drawn with paths, or win32k's menu bar.
- 2026-12-11: Notepad++ (0112) shows the same thing: its tab bar and status bar are black. NtUserGetUpdateRgn, now there, did not change it. Candidates: DefWindowProc's WM_PRINT (0x317, asked for 3 times) and the GDI paths. Both programs: tools/apps-check.sh, the pictures in CACHE/shot.
- 2026-12-11: Two causes. (1) Notepad++ paints its tab bar and status bar by sending them WM_PRINT (PRF_CLIENT|PRF_ERASEBKGND) into a memory DC, and DefWindowProc's win32k part did not handle it. It now does, as win32k's DefWndPrint: PRF_CHECKVISIBLE, then WM_ERASEBKGND and WM_PRINTCLIENT with the DC (PRF_NONCLIENT, CHILDREN, OWNED not done, as in ReactOS). (2) SumatraPDF draws its tabs in the title bar through GDI+, which on a DC uses GDI paths. NOT now has them, per DC in logical coordinates. BeginPath, EndPath, AbortPath and CloseFigure. Inside a path, LineTo, Polygon, Polyline, PolylineTo and Rectangle record instead of drawing. PolyDraw (MOVETO, LINETO, BEZIERTO, CLOSEFIGURE) records in a path and draws otherwise. FillPath, StrokePath and StrokeAndFillPath flatten (Beziers as 16 lines) and fill all figures at once by the fill mode. PathToRegion and SelectClipPath. Also a bug that predates this: NOT read the fill mode from DC_ATTR's jFillMode, but gdi32 sets lFillMode, so WINDING never worked, in Polygon either. user/ntpath.c (15 checks: fills, ALTERNATE and WINDING, a Bezier, the region's box, a clip path, PolyDraw drawing) is in the suite now. Notepad++: tab bar and status bar drawn. SumatraPDF: its title-bar tabs drawn ('Home', 'hello.pdf').
- 2026-12-11: open -> done. WM_PRINT; GDI paths; lFillMode

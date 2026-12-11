---
id: 0115
type: bug
area: proc
prio: 50
parent: 0083
blocked-by:
owner:
created: 2026-12-11
summary: 
---

# 0115 GDI paths (BeginPath, PolyDraw, EndPath, FillPath) and SumatraPDF's black menu band (0113)

What and why.

Done when: 

## Log

- 2026-12-11: opened.
- 2026-12-11: SumatraPDF 3.5.2 (tools/apps-check.sh sumatrapdf) renders its page, but NOT lacks NtGdiBeginPath, NtGdiPolyDraw, NtGdiEndPath and NtGdiFillPath (19/13/6/6 calls at start). A black band covers its menu bar and the title's text (picture: CACHE/shot/sumatrapdf). Next: check whether the band is the menu drawn with paths, or win32k's menu bar.

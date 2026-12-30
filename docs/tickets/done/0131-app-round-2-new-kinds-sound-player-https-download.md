---
id: 0131
type: umbrella
area: proc
prio: 50
parent: 0083
blocked-by:
owner:
created: 2026-12-12
summary: App round 2: new kinds of program: a sound player (mpg123), HTTPS downloads (curl, aria2), printing (spooler, SumatraPDF to PDF)
---

# 0131 App round 2: new kinds (sound player, HTTPS download, printing)

What and why.

Done when: 

## Log

- 2026-12-12: opened.
- 2026-12-13: All four done: 0132 (mpg123 plays an MP3 through waveOut), 0133 (curl's HTTPS download, and aria2), 0134 (printing through the spooler to a file printer), 0137 (a program's print menu: GDI printing to PDF, SumatraPDF). apps-check runs each kind (mpg123, curl, aria2, sumatrapdf-print) and all 11 apps PASS with clang-cl's DLLs (0142) and Flate PDFs (0143). Closed.
- 2026-12-13: open -> done.

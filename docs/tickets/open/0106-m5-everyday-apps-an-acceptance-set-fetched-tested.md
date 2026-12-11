---
id: 0106
type: feature
area: proc
prio: 50
parent:
blocked-by:
owner:
created: 2026-12-10
summary: An acceptance set of everyday apps (7-Zip, Notepad++, IrfanView, SumatraPDF, a VS 2015+ app; PuTTY works), fetched on the fly and never shipped, each with a scripted rulswtest APP run and a picture check; the measure for M5
---

# 0106 M5: everyday apps: an acceptance set, fetched, tested

Part of 0083's M5 (Wine's higher DLLs, everyday apps). From the M5 survey of
2026-12-10 (13 ReactOS programs in rulswtest's APP mode; see 0083's log).

M5's measure: a set of everyday programs, fetched on the fly (never shipped; licences recorded), each run by a script in rulswtest's APP mode with input and a picture check, so regressions show.

Done when: the set (7-Zip, Notepad++, IrfanView, SumatraPDF, a VS 2015+ program, PuTTY) is chosen, fetched by a tool, and runs in rulswtest; failures become tickets.

## Log

- 2026-12-10: opened.
- 2026-12-11: From 0100: Wine's msvcp140 is in place (tools/not-winrt.sh) but no real C++ program built with the shared runtime (/MD) has run on it yet: pick one for the acceptance set.

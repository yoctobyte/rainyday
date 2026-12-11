---
id: 0113
type: bug
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-11
summary: 
---

# 0113 SumatraPDF 3.5.2 loads its PDF but never shows a window (0106)

What and why.

Done when: 

## Log

- 2026-12-11: opened.
- 2026-12-11: From 0106 (tools/apps-check.sh sumatrapdf, APPREG=1). Its log: settings loaded, 'LoadDocument: 1 pages for C:\apps\hello.pdf', 'DisplayModel::BuildPagesInfo took 0.39 ms', then nothing more. No window reaches the display in 45 s; the process is still alive (killed at the end). NOT logged: NtFlushVirtualMemory not implemented, csr server 3 call 1029 not implemented, and class {9e56be60-c50f-11cf-9a2c-00a0c90a90ce} not registered. Next: what its threads wait on.

---
id: 0113
type: bug
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-11
summary: SumatraPDF 3.5.2 loaded its PDF but showed no window: advapi32 waited for RpcSs (no services ran); fixed with APPSTART services and DIB sections over the app's section
---

# 0113 SumatraPDF 3.5.2 loads its PDF but never shows a window (0106)

What and why.

Done when: 

## Log

- 2026-12-11: opened.
- 2026-12-11: From 0106 (tools/apps-check.sh sumatrapdf, APPREG=1). Its log: settings loaded, 'LoadDocument: 1 pages for C:\apps\hello.pdf', 'DisplayModel::BuildPagesInfo took 0.39 ms', then nothing more. No window reaches the display in 45 s; the process is still alive (killed at the end). NOT logged: NtFlushVirtualMemory not implemented, csr server 3 call 1029 not implemented, and class {9e56be60-c50f-11cf-9a2c-00a0c90a90ce} not registered. Next: what its threads wait on.
- 2026-12-11: Two causes, both fixed. (1) A COM class it asks for is not in-process, so combase looks for RpcSs. With no service manager running, advapi32 waits up to 180 s on SvcctrlStartEvent_A3752DX, with the main thread blocked before the window is made. apps-check now runs services (APPSTART=1), as Windows always has them. (2) Its page and toolbar bitmaps are CreateDIBSection over a section it made itself (CreateFileMapping), which NOT refused ('Couldn't render the page'). NtGdiCreateDIBSection now maps the bits for an application's section: a file-backed one shared at the offset's page, a pagefile one anonymous, as NOT's NtMapViewOfSection. apps-check now also requires the PDF's red in the window (and JPEGView's red and blue). SumatraPDF: PASS, 'Hello from NOT' and the red rectangle drawn. Left over: GDI paths and a black menu band, 0115-gdi-paths-beginpath-polydraw-endpath-fillpath-and.md.
- 2026-12-11: open -> done. renders its PDF: services run; DIB sections over the app's own section

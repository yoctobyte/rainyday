---
id: 0114
type: bug
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-11
summary: JPEGView 1.3.46 showed no window: services, WS_VISIBLE set through SetWindowLong never reached the display, missing NT calls; fixed
---

# 0114 JPEGView 1.3.46 shows no window; NtNotifyChangeDirectoryFile, NtFlushVirtualMemory, CallOneParam 0x40, csr 1029 missing (0106)

What and why.

Done when: 

## Log

- 2026-12-11: opened.
- 2026-12-11: From 0106 (tools/apps-check.sh jpegview, APPREG=1, test file user/apps/redblue.jxl: its JPEG XL codec DLLs are VS 2015+ /MD C++ over Wine's msvcp140, the /MD program 0100 asked for). Without APPREG, CLSID_WICImagingFactory is not registered; with it, still no window in 45 s, and the process stays alive. Not implemented: NtNotifyChangeDirectoryFile (it watches its folder), NtFlushVirtualMemory, NtUserCallOneParam routine 0x40, csr server 3 call 1029.
- 2026-12-11: Three causes. (1) Services (APPSTART, as 0113). (2) JPEGView's main window is a modal dialog that shows itself through SetWindowLong(GWL_STYLE, ...|WS_VISIBLE). NOT stored the bit but never told the display, and the later ShowWindow then saw no change. A style write that changes WS_VISIBLE now invalidates and shows (or hides) the window, and a top-level one reaches the backend; as win32k, nothing is activated. (3) apps-check passed C:/apps/redblue.jxl, and JPEGView splits paths on backslashes ('The directory . does not contain any image files'), so it now gets C:\apps\redblue.jxl, as a user would type. Also NtUserCallOneParam routine 64, SHOWCURSOR (pre-Vista numbering, now in tools/w32k-layout.sh's list): the thread's display count; hiding the host's pointer comes later. JPEGView: PASS. Its JPEG XL codec (VS 2015+ /MD C++ over Wine's msvcp140) decodes redblue.jxl, and the red rectangle on blue is drawn in 'redblue.jxl - JPEGView'. Still logged as not implemented: NtNotifyChangeDirectoryFile, NtFlushVirtualMemory, csr server 3 call 1029.
- 2026-12-11: open -> done. shows redblue.jxl: style-made visibility reaches the display; ShowCursor

---
id: 0114
type: bug
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-11
summary: 
---

# 0114 JPEGView 1.3.46 shows no window; NtNotifyChangeDirectoryFile, NtFlushVirtualMemory, CallOneParam 0x40, csr 1029 missing (0106)

What and why.

Done when: 

## Log

- 2026-12-11: opened.
- 2026-12-11: From 0106 (tools/apps-check.sh jpegview, APPREG=1, test file user/apps/redblue.jxl: its JPEG XL codec DLLs are VS 2015+ /MD C++ over Wine's msvcp140, the /MD program 0100 asked for). Without APPREG, CLSID_WICImagingFactory is not registered; with it, still no window in 45 s, and the process stays alive. Not implemented: NtNotifyChangeDirectoryFile (it watches its folder), NtFlushVirtualMemory, NtUserCallOneParam routine 0x40, csr server 3 call 1029.

---
id: 0100
type: feature
area: proc
prio: 60
parent:
blocked-by:
owner:
created: 2026-12-10
summary: Today's MSVC-built programs need the Universal CRT forwarders (api-ms-win-crt-*, none in ReactOS's system32) and vcruntime140/msvcp140: Wine's, built into NOT's system32; checked with a real VS 2015+ program
---

# 0100 M5: modern runtimes: UCRT forwarders and the VC++ 2015+ runtime

Part of 0083's M5 (Wine's higher DLLs, everyday apps). From the M5 survey of
2026-12-10 (13 ReactOS programs in rulswtest's APP mode; see 0083's log).

Most of today's Windows programs are built with Visual Studio 2015 or later: they import api-ms-win-crt-*.dll (none in ReactOS's system32) and vcruntime140/msvcp140. Wine has the forwarders and its own msvcp140/vcruntime140 over ucrtbase.

Done when: a VS 2015+ console and GUI program (fetched, not shipped) runs under NOT.

## Log

- 2026-12-10: opened.
- 2026-12-11: open -> working. started
- 2026-12-11: Done.
- Runtime: tools/not-winrt.sh builds the VS 2015+ runtime. It makes forwarders for the UCRT's 15 API sets (api-ms-win-crt-*-l1-1-0) to ReactOS's own ucrtbase; ReactOS's ntdll maps them only in a Windows 10 compatibility mode. It also takes Wine's vcruntime140(_1) and msvcp140(_1, _2, _atomic_wait, _codecvt_ids) from the host's wine package (WINE_PE=), as they are, except msvcp140_atomic_wait's kernelbase import is renamed kernel32 (tools/pe-tool.py).
- kernel32: ReactOS's kernel32 is Server 2003's, so these programs (and Wine's DLLs) do not load: they import GetTickCount64, the thread pool, SRW locks and the like. New patch not/reactos/0008 exports kernel32's Vista and Windows 7 calls; their code is kernel32_vista's, already linked in, and the ntdll forwards point to ntdll_vista. It also adds the SRW lock try-forms and WaitOnAddress. rulswtest passes with it, including the patched-kernel32 ntm3 run.
- NOT: NtQueryInformationFile now answers FileInternalInformation (the inode: GetFileInformationByHandle's index; ntm3 checks it).
- Bundling: not-bundle adds all of the above. rulswtest APPWINRT=1 stages it.
- Check, with fetched Python 3.8.10 embeddable for x64 (VS 2017, UCRT dynamic, Microsoft's vcruntime140 removed so Wine's is used), APPWINRT=1 APPSTART=1: python.exe runs a script (sqlite, json, hashlib, ctypes, GetTickCount64), and pythonw.exe shows a MessageBox.
- Notes: Python's random numbers need the crypto provider: rsaenh registered (not-register) and lsass running (not-start). A script named con.py cannot open: CON is a DOS device name, as on Windows before 11.
- Not yet run by a real program: Wine's msvcp140 (its imports all resolve); logged on 0106.
- 2026-12-11: working -> done. VS 2015+ console and GUI program run (Python 3.8)

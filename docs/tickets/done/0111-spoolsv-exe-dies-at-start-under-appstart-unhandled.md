---
id: 0111
type: bug
area: proc
prio: 30
parent: 0083
blocked-by:
owner:
created: 2026-12-11
summary: spooler starts: x64 print environment, winprint in prtprocs\x64, thread start stack alignment
---

# 0111 spoolsv.exe dies at start under APPSTART (unhandled exception, garbage RIP)

ReactOS's spooler (spoolsv.exe, localspl) should start under NOT's services (APPSTART=1).

Done when: user/ntspool.c (APPSTART=1) sees the Spooler running, winprint among the Windows x64 print processors and EnumPrinters working.

## Log

- 2026-12-11: opened.
- 2026-12-11: Seen in every APPSTART=1 run while working on 0105 (pid 97, 101, 103, 95), and before 0105's changes too: 'Unhandled exception c0000005 at FFFFFFFFFFFFFFFF', RIP 0x14000a849 (mid-instruction in spoolsv.exe's code, so a bad jump), RBP 0, then hard error 0xd0000144. NOT's hard-error line now names the process. The printer spooler is not needed by anything tested yet.
- 2026-12-12: Three causes. (1) NOT's registry had only the 'Windows NT x86' print environment (from the x86 hive); localspl looks for 'Windows x64', so _OpenEnvironment failed with 1805 and localspl's DllMain failed (1114). Added hivesys.inf's three [AddReg.NTamd64] entries to machine.reg. (2) winprint.dll must be in system32\spool\prtprocs\x64: rulswtest (APPSTART=1) and not-bundle.sh now put it there. (3) The crash in this ticket (0xd0000144, movdqa at spoolsv+0xa849): every thread made through the ISO's kernel32 started with its stack 8 bytes off. That kernel32 already gives StackBase-0x28 as the context's RSP, and NOT took another 0x28 off. NOT now takes the 0x28 off only from a 16-aligned RSP. tools/unwind.py found it (it now prints each frame's RSP). Verbose mode logs each new thread's RIP, RSP and stack. New test user/ntspool.c (APPSTART=1; not in the plain suite): Spooler running, winprint among the x64 print processors, EnumPrinters 1 printer, 'ntspool: ok'.
- 2026-12-12: Checks, with the host at load 20 on 12 cores (other sessions). Plain suite with the fix: 5 runs, the last one PASS. Two runs failed in fc.exe, which is 0116 (seen before this fix). One hung after nthello, and one timed out in ntcon's key test; neither came back. Without the fix: 1 run, PASS. apps-check: putty, 7zip, sumatrapdf, jpegview PASS; notepadpp failed once (empty 'new 1', no exception) and was rerun alone.
- 2026-12-12: notepadpp rerun alone: PASS. Done.
- 2026-12-12: open -> done.

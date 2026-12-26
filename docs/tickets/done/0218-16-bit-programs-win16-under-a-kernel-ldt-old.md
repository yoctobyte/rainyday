---
id: 0218
type: feature
area: proc
prio: 80
parent: 0200
blocked-by:
owner:
created: 2026-12-26
summary: 0200's M4, owner 12-23: low prio. Win16 needs a kernel LDT (rainyday's); DOS programs need an emulator (DOSBox as a Linux program is the cheap way).
---

# 0218 16-bit programs: Win16 under a kernel LDT, old installers' 16-bit stubs, DOS through DOSBox

0200's child 9 and M4: its notes there say what each part needs. In short:

- Win16 (16-bit protected mode) runs natively in compat mode with an LDT, as Wine 11's WoW64 does (krnl386.exe16,
  winevdm). That needs a kernel LDT (rainyday's: modify_ldt with 16-bit segments, DPL 3 only, no call gates, an
  espfix64-style fix for 16-bit stacks). Security-sensitive.
- Old installers' 16-bit stubs (InstallShield, ACME): swapped for 32-bit equivalents as 64-bit Windows does, or run
  under Win16.
- DOS (real mode): long mode has no virtual-8086 mode. DOSBox(-X) as a Linux program, no kernel work.

Owner 12-23: "relevant to installers and some old database stuff, low prio".

Done when: a Win16 program and a DOS program each run to a checked output, in the suite or apps-check.

## Log

- 2026-12-26: opened.
- 2026-12-26: 12-26: DOS part done: NOT runs a DOS program (MZ with no newer header, or a .COM) through a DOS runner when /usr/lib/not/dosrun is there: NtCreateSection gives its image section a kind of its own, NtQuerySection describes it as a console program, and the process execs the runner with the program, its command line and directory (nt_spawn.c's dos_exec), so kernel32's CreateProcess and the parent's wait work unchanged (no NTVDM, no VDM protocol). Test-only runner: tools/dos-overlay.sh (Alpine's dosbox-staging 0.82: headless through SDL's offscreen video, mouse capture off). tools/dos-check.sh PASS from a 64-bit and a 32-bit program (jobs 7fba, 3876): DOSOK.COM's arguments arrive, its file is written. Left: the DOS program's exit code (DOSBox exits 0), whether DOSBox goes in the real image (the owner's), Win16 (a kernel LDT: rainyday's, when taken up).
- 2026-12-26: 12-26: Win16 under way, without a kernel LDT: otvdm (winevdm v0.9.0, GPL-2.0, fetched and pinned, its own 16-bit CPU) at C:\otvdm; NOT gives an NE image otvdm's section and puts otvdm's name and the program's path in its command line (tools/win16-check.sh, user/win16ok.c built by Open Watcom, tools/mkne.py a hand-made NE as the fallback). Found and fixed on the way: a 64-bit program could not start a 32-bit one at all (NtCreateSection refused PE32 from a 64-bit caller: the 64-bit cmd said 'Bad command or filename'; rulswtest now needs cmd64to32); NtAllocateVirtualMemory took base 1 (the null page's old trick) for 'anywhere' (now refused, as Windows 8+); the i386 runtime set had no vcruntime140 (Wine's i386 one now, not-winrt WINE32); WoW64's 32-bit TEB lacked the 64-bit TEB's address at 0xF70 (otvdm reads it; ReactOS's i386 gdi32 counted its batch there: ReactOS patch 0067 moves the count to the 64-bit TEB, as Windows has it). i386 tree sys32-o building with 0067.
- 2026-12-26: 12-26: win16-check PASS (job 4b6d, i386 tree sys32-o with patch 0067): user/win16ok.c by Open Watcom runs under otvdm and writes WIN16_OK. Suites PASS (WOW32 de15, default 61c8). Landed e350c270. Left: otvdm stays alive after the program ends (ntdos's wait times out, exit 259).
- 2026-12-26: 12-26: otvdm stayed alive after the program ended: a deadlock. The task thread's ExitThread (LdrShutdownThread, holding the loader lock) ran krnl386's DLL_THREAD_DETACH, TASK_ExitTask, which waits for the Win16 lock; the main thread held that lock and called GetProcAddress, which in ReactOS takes the loader lock (Windows since Vista: not). Found with new NOT_TRACE items: result (answers, created handles) and locks (a WoW64 process's loader/PEB lock owners and the 32-bit stack at each wait). ReactOS patch 0068: GetProcAddress resolves a plain export without the loader lock while another thread holds it. Trees sys32-p and sys-t building.
- 2026-12-26: 12-26: with ReactOS patch 0068 (i386 tree sys32-p) otvdm ends with its last task: win16-check needs 'waited 0, exit 0', PASS (dba3). A Win16 GUI program (user/win16gui.c, Open Watcom; win16-check WIN16_GUI=1) opens, paints and closes its window, PASS (ae63: picture 'Win16 on NOT.ppm'). otvdm's GDI asked NtGdiGetBitmapBits: it and NtGdiSetBitmapBits are implemented now (ntpaint round-trips both, 64- and 32-bit). DOS programs' exit codes now come through (dosrun's batch reads ERRORLEVEL; dos-check needs exit 7, PASS 4f18). Suites PASS: default b55a, WOW32 49c7 (wow32-t). amd64 tree sys-t with 0068 building.
- 2026-12-26: 12-26: done when met: apps-check dos, win16, win16gui PASS (b32b; ReactOS trees sys32-q/sys-u with patches 0068, 0069). Found on the way: ReactOS's LoadLibrary of a loaded DLL took the loader lock (Windows 8+ does not): patch 0069; 32-bit win32k calls' argument overlays: a kernel call ending inside a callback (otvdm's NtResetEvent in WM_NCPAINT) took BeginPaint's, so its PAINTSTRUCT had no DC and Win16 drawing went nowhere (now: a call's own overlay first, else one at its own depth); NtUserWaitForInputIdle answered (idle). Win16 programs starting a 32-bit one (installer stubs, user/win16exec.c) work: win16exec PASS (2475, fa11), but otvdm's exit after it hangs now and then (b32b): its call_exit thread's exit() and the exiting task thread holding the loader lock; on request in apps-check only. Suites PASS: WOW32 c2e0 (wow32-u, sys32-q), default b135 (sys-u).
- 2026-12-26: open -> done. apps-check's dos, win16, win16gui PASS; the win16exec exit race: ticket follow-up

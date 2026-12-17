---
id: 0144
type: research
area: proc
prio: 60
parent: 0083
blocked-by:
owner:
created: 2026-12-13
summary: 32-bit (x86) Windows programs on NOT: absent today in NOT and the kernel. Design options and a recommendation for the owner, before any app round that needs them.
---

# 0144 32-bit Windows programs (WoW64): where NOT stands, and a design

Asked by poke 2026-12-13: most Windows software people have is still 32-bit, so before app round 3, find out where
NOT stands and write a design.

## Where things stand (2026-12-13, read from the code)

- **NOT:** none. not/peload.c refuses anything but x86-64 PE32+ ("not x86-64 (32-bit PE: not yet)"); a 32-bit-only
  .NET program is refused too; NtQueryInformationProcess(ProcessWow64Information) answers "not WOW64". Every NT and
  win32k call NOT serves assumes the 64-bit layouts (pointers, handles, UNICODE_STRING, CONTEXT).
- **Kernel (rainyday's):** almost none. The GDT has a 32-bit user code segment (USER32_CS 0x23, for SYSRET's
  layout); a SYSCALL from compat mode returns -ENOSYS (syscall32_ignore); there is no int 0x80 or int 0x2e entry;
  RULSW (kernel/rulsw.c) knows only the AMD64 CONTEXT, and exceptions and signal frames are 64-bit only. USER_ILP32
  is for 32-bit kernels (ESP32), not compat mode under x86_64.
- **ReactOS:** its i386 build is its mature one, but there is **no WoW64** in ReactOS (no wow64.dll, wow64cpu,
  wow64win). Its i386 ntdll enters the kernel through `call [SharedUserData+0x300]` (SystemCall): the kernel
  points it at KiFastSystemCall (sysenter) or KiIntSystemCall (int 0x2e). Whoever maps that page chooses the way
  in, which matters: AMD CPUs do not allow SYSENTER from compat mode.
- **Wine** has a WoW64 (since Wine 8's "new WoW64": wow64.dll, wow64cpu.dll, wow64win.dll, PE DLLs, LGPL), but
  wow64win thunks Wine's win32u interface, not ReactOS's win32k one (NOT's).

## Options

A. **Windows' own design, in the process (recommended).** A 32-bit process has the 64-bit ntdll (ReactOS amd64,
   as now) and a WoW64 layer: 32-bit code runs in compat mode (CS 0x23); ReactOS's i386 ntdll's SystemCall
   pointer leads to a transition stub (a far jump to CS 0x33) that turns each 32-bit NT call into the 64-bit one
   (structures widened, pointers zero-extended) and calls the 64-bit ntdll, which goes to NOT as today.
   - NOT unchanged at its core: every call still arrives 64-bit. Only process creation (a 32-bit image, the
     address space kept under 4 GiB, a 32-bit TEB/PEB beside the 64-bit ones) and ProcessWow64Information.
   - Kernel: small. Far jumps between 0x23 and 0x33 are user-mode only; it needs a thread to be able to start or
     sit in compat mode (CS/SS kept, not forced to USER_CS on CONTEXT), faults in compat mode delivered to NOT
     as now (a 32-bit CONTEXT is the WoW64 layer's business, as on Windows), and nothing else.
   - The work is the thunks: ntdll's 296 NT calls (sysfuncs.lst) (Wine's wow64.dll may serve as is, or as the model: to be
     tried) and ReactOS's win32k calls (741 NtUser/NtGdi in w32ksvc64.h; ours, mostly generated from ReactOS's w32ksvc tables
     with hand thunks for structures that hold pointers), plus the 32-bit CONTEXT and exception dispatch
     (KiUserExceptionDispatcher in 32 bits).
B. **NOT serves 32-bit calls itself.** The i386 ntdll's int 0x2e reaches the kernel from compat mode, RULSW
   forwards it with a 32-bit flag, and NOT thunks every structure on its side. The same thunks as A, but in NOT,
   plus a 32-bit syscall entry, 32-bit CONTEXTs and exception frames in the kernel: more kernel code, and NOT's
   core grows. No gain over A that I can see.
C. **Only 64-bit programs** (today). Simplest; leaves most installed software out.

## Material either way

The 32-bit ReactOS DLLs: the i386 ISO of the same commit (56ca095), or built with clang-cl for i386 (our
wrapper is amd64-only today; ReactOS's i386 gcc PSEH registers frames at run time and is the well-used one).

## Rough cost of A

Kernel: a few days (rainyday's). NOT: process creation and the 32-bit loader, ~1 week. The thunks: ntdll's
1-2 weeks (less if Wine's wow64.dll fits), win32k's 2-3 weeks. First milestone: a 32-bit console program (mingw
-m32) prints and exits; then a 32-bit GUI program; then app round 3's 32-bit kind.

## For the owner

Option A, B or C? (Morning list.)

Done when: 

## Log

- 2026-12-13: opened.
- 2026-12-13: Owner 2026-12-13: C for now (32-bit has been phased out for over a decade; Wine is there for it). But A, reusing Wine's system-call half (wow64.dll, wow64cpu.dll), is worth investigating with numbers: the owner would rather reuse existing code. Next: what Wine's WoW64 needs from the 64-bit ntdll and from the kernel, what fits ReactOS's, and how big the rest is.
- 2026-12-13: Investigation of A reusing Wine's system-call half (Wine 10.0: the host's PE builds in /usr/lib/x86_64-linux-gnu/wine/x86_64-windows, sources sparse-cloned in /scratch/rainyday/wine-src). Sizes: wow64.dll ~11,000 lines (1.08 MB built; the NT call thunks), wow64cpu.dll 430 lines (the mode switch), wow64win.dll ~7,700 lines (thunks Wine's win32u interface: of no use against NOT's ReactOS win32k). What reuse needs, measured: (1) wow64.dll imports 265 ntdll symbols; ReactOS's amd64 ntdll lacks 52 (31 NT6+ Nt calls, 17 Rtl helpers incl. RtlWow64Get/SetThreadContext, RtlWow64GetProcessMachines, RtlFindExportedRoutineByName, 4 Wine-only: debug output, NT<->Unix file names); NOT's impfix covers 1 (RtlRunOnceExecuteOnce), 51 to provide (the NT6 Nt calls as not-implemented stubs, ~15 Rtl ones for real). (2) It is wired to Wine's own 32-bit ntdll: Wine's syscall numbering (ALL_SYSCALLS32), and exports it writes into at start (__wine_syscall_dispatcher, __wine_unix_call_dispatcher, KiRaiseUserExceptionDispatcher), plus the 64-bit LdrSystemDllInitBlock. With ReactOS's i386 ntdll: a 296-entry number remap (generated), those exports or a small patch to wow64's process_init, and SharedUserData->SystemCall pointed at wow64cpu's entry (the stub layouts match: mov eax,N; call [..]; ret). Wine's i386 userland instead does not fit: its kernelbase and user32 talk to Wine's console and win32u, not NOT's. (3) ReactOS's amd64 ntdll must hand an i386 image to wow64 (Wow64LdrpInitialize) and call Wow64PrepareForException on faults: a patch, ~100-200 lines. (4) Kernel (rainyday's): wow64cpu switches modes in user mode (ljmp/iretq between CS 0x23 and 0x33, Rainyday's selectors already), but loads fs from a selector whose base is the 32-bit TEB: an LDT or a set_thread_area-style per-thread GDT data slot (a security-sensitive area), and compat-mode faults delivered as now. (5) NOT: the 32-bit image and both ntdlls mapped, PEB32/TEB32, allocations under 4 GiB (wow64 passes zero_bits), ProcessWow64Information, SystemEmulationBasicInformation and friends. (6) The win32k half stays ours: 739 calls (w32ksvc32.h). Numbers: reusing wow64.dll saves the NT thunks (~1-2 weeks of 3-5); left: kernel 3-5 days, NOT 1-2 weeks, glue and the two ntdll patches ~1 week, win32k thunks 2-3 weeks, the i386 ReactOS DLLs (the i386 ISO of 56ca095, or clang-cl for i386) a few days: about 5-7 weeks in all, against 6-9 writing everything. The win32k thunks are the bulk either way. Owner's call stands: C for now.
- 2026-12-17: 12-17, closed: the owner chose C (64-bit only; 32-bit programs have Wine), via poke. The investigation of A above stays on record (about 5-7 weeks; wow64.dll reuse saves the NT thunks).
- 2026-12-17: open -> done.

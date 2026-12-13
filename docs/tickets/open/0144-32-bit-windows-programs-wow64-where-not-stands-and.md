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

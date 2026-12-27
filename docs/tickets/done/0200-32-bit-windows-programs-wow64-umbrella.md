---
id: 0200
type: umbrella
area: proc
prio: 80
parent: 0083
blocked-by:
owner:
created: 2026-12-23
summary: 32-bit Windows programs on NOT (WoW64), and later 16-bit ones. Owner 12-23: 32-bit matters, users expect it (it reverses 0144's "64-bit only"). 16-bit (old installers, old database software) is low prio.
---

# 0200 32-bit (and later 16-bit) Windows programs: WoW64 on NOT

The owner on 2026-12-23: "i think 32 bit is most relevant ... 32-bit support is actually important, since that is
what users will expect." 16-bit is "relevant to installers and some old database stuff, low prio". This reverses
0144's decision C (64-bit only, 12-13). 0144's investigation (option A: Windows' own WoW64 design in the process,
reusing Wine's system-call half) is the base. The numbers below are re-measured against Wine 11.0, the base since
0145, and ReactOS 2f40c31.

## Why it matters more than "32-bit has been phased out"

- **Installers.** Most NSIS and Inno Setup installers are 32-bit PE, even those that install 64-bit programs. Without
  32-bit, many 64-bit apps can't be installed. Today the app rounds take the portable zips only.
- **Older software and plug-ins:** 32-bit-only programs, old games, line-of-business and database front ends.

## Where things stand (2026-12-23, read from the code)

- **NOT:** `not/peload.c` refuses PE32 ("not x86-64 (32-bit PE: not yet)"); every call layout is the 64-bit one.
- **Kernel:** as on 12-13. The GDT has USER32_CS (0x23, cpu.c). SYSCALL from compat mode gives -ENOSYS
  (`syscall32_ignore`). There is no int 0x80 entry, no set_thread_area or modify_ldt, and no LDT.
- **Wine 11.0** (/scratch/rainyday/us/wine/wine-11.0). The new WoW64 is the default mode and is what this plan
  reuses. Sizes:

  | DLL | Lines | Role |
  |---|---|---|
  | wow64.dll | 8,479 | The NT call thunks: the one to reuse |
  | wow64cpu.dll | 449 | The mode switch |
  | wow64win.dll | 8,311 | Wine's win32u interface, not NOT's ReactOS win32k: no use to us |

  On Linux, Wine's 32-bit TEB selector comes from `set_thread_area` through `int $0x80`, called from 64-bit code
  (`alloc_fs_sel`, dlls/ntdll/unix/signal_x86_64.c). Wine 11's ANNOUNCE: "16-bit applications are supported in the
  new WoW64 mode" (through NtSetLdtEntries, so an LDT; krnl386.exe16 and winevdm are there).
- **ReactOS 2f40c31:** an i386 build is ReactOS's main one, but it has no WoW64 of its own. Call tables:
  296 NT calls (sysfuncs.lst) and 741 win32k calls (w32ksvc32.h).
- **Toolchain:** i686-w64-mingw32-gcc is on plexus, enough for 32-bit test programs.

## Design (0144's option A)

A 32-bit process holds the 64-bit ntdll (ReactOS amd64, as now) plus a WoW64 layer. The 32-bit code runs in compat
mode (CS 0x23). ReactOS's i386 ntdll enters through `SharedUserData->SystemCall`, pointed at wow64cpu's mode switch.
wow64.dll widens every NT call and calls the 64-bit ntdll, which reaches NOT as today. **NOT's core keeps seeing
64-bit calls only.**

## Children (to open as each starts)

1. **0201: kernel, compat mode for user threads (rainyday's).**
   - A thread runs and faults in compat mode with its state whole: CS 0x23, its signal frame, sigreturn and RULSW's
     exception path.
   - A per-thread 32-bit fs base: set_thread_area's GDT TLS slots, through x86-64 Linux's own 64-bit
     set_thread_area (syscall 205: its number is in unistd.h, not implemented yet). NOT delegates it into each 32-bit
     thread as the thread starts, as Windows' kernel sets its TEB selector (0x3B). This needs no int 0x80: that is
     only Wine's Unix side's way, and ours is not Wine's Unix side.
   - Mappings under 4 GiB.
   - Security-sensitive: core kernel, under 0051's review.
2. **ReactOS i386 userland:** tools/ros-system32.sh for i386 on seven (gcc i386 is ReactOS's well-used build, PSEH2
   included), into the same patch set (not/reactos/2f40c31/).
3. **NOT: 32-bit processes.**
   - peload takes PE32 (32-bit image under 4 GiB), maps both ntdlls, and builds PEB32/TEB32 beside the 64-bit ones.
   - ProcessWow64Information, SystemEmulationBasicInformation and friends; CreateProcess of a 32-bit image.
4. **wow64.dll glue.**
   - The ~52 imports ReactOS's amd64 ntdll lacks (0144's count, to recount against Wine 11): NT6 stubs and ~15 Rtl
     ones for real.
   - The syscall-number remap from ReactOS i386 to Wine's (generated).
   - A ReactOS ntdll patch: Wow64LdrpInitialize, and Wow64PrepareForException on faults.
5. **NOT's own thunks where Wine has none.**
   - CSR messages (console, basesrv's process creation): Wine has no csrss, so wow64.dll doesn't widen them.
   - The AFD and other ioctls that carry pointers, where Wine's don't fit ours.
6. **win32k thunks (the bulk):** 741 NtUser/NtGdi calls, mostly generated from ReactOS's tables, with hand thunks for
   structures that hold pointers; user-mode callbacks (window procedures, KeUserModeCallback) in 32 bits.
7. **Graphics and sound for 32-bit:** 32-bit opengl32 and Vulkan through not-gpu's protocol, D3D (Wine 11's wined3d
   i386, DXVK x86), notaud.
8. **Tests and app rounds.** Each pins an app by its hash and checks a fixed output.
   - Programs: a `-m32` console hello, then GUI, then the same suite cases built 32-bit.
   - Apps: 32-bit builds of the round 1-6 apps, then NSIS and Inno installers run to completion.
9. **16-bit (low prio).** Long mode has no virtual-8086 mode, so DOS (real-mode) programs need an emulator: that is
   why 64-bit Windows has no NTVDM.
   - 16-bit protected-mode code does run natively in compat mode with an LDT: Win16 programs, the way Wine 11's
     WoW64 runs them (krnl386.exe16, winevdm).
   - Needs a kernel LDT: modify_ldt with 16-bit segments, DPL 3 only, no call gates, and an espfix64-style fix for
     16-bit stacks. Security-sensitive.
   - Old installers' 16-bit stubs: 64-bit Windows swaps the known ones (InstallShield, ACME) for 32-bit equivalents;
     we can do the same, or run them under Win16.
   - DOS programs: DOSBox(-X) as a Linux program on Rainyday, or an emulating NTVDM. This is the cheap way, and it
     needs no kernel work.

## Milestones

- **M1:** a 32-bit console program (`i686-w64-mingw32-gcc`) prints and exits under NOT. Needs children 1-5.
- **M2:** a 32-bit GUI program, then the 32-bit suite cases. Needs child 6.
- **M3:** 32-bit apps and installers (NSIS, Inno) in apps-check. Needs child 7 for the graphics apps.
- **M4 (low prio):** Win16 under the LDT, the installer stubs, DOS under DOSBox.

## Cost (rough, from 0144, adjusted)

| Part | Estimate |
|---|---|
| Kernel (rainyday's) | 3-5 days |
| ReactOS i386 build | a few days |
| NOT process creation and loader | 1-2 weeks |
| wow64.dll glue, the two ntdll patches, CSR thunks | ~1-1.5 weeks |
| win32k thunks and callbacks | 2-3 weeks |
| **M1-M3** | **about 6-8 weeks** |
| M4 | 1-2 weeks more (a kernel LDT, Win16), or a few days for DOS only through DOSBox |

## Open questions

- ~~int 0x80 or a patched wow64cpu?~~ Neither: on Linux, Wine's selector comes from its own Unix-side ntdll, which
  NOT does not use. NOT delegates the 64-bit set_thread_area (205) into the thread (log 12-23).
- 16-bit: is DOSBox for DOS enough, or are Win16 programs wanted too (that means a kernel LDT)?

Done when: M1-M3 pass in the suite and apps-check. M4 gets its own ticket when it is taken up.

## Log

- 2026-12-23: opened from the owner's request: investigate 32-bit (and 16-bit, low prio) and make an umbrella. 0144's
  design re-measured against Wine 11.0: the new WoW64 is Wine's default and supports 16-bit; its 32-bit fs selector
  comes from set_thread_area through int 0x80. ReactOS 2f40c31 has 296 NT and 741 win32k calls.
- 2026-12-23: Measured against Wine 11.0 and ReactOS 2f40c31 (wow64.dll and wow64cpu.dll built from the 11.0 tarball on plexus).
(1) wow64.dll imports 272 ntdll symbols. ReactOS's amd64 ntdll (sys-j) lacks 55 of them: 35 Nt calls and 20 others (RtlWow64Get/SetThreadContext, RtlWow64GetProcessMachines, RtlWow64GetThreadSelectorEntry, the 4 cross-process work-list calls, the extended-context trio, RtlFindExportedRoutineByName, RtlCreateProcessParametersEx, RtlExitUserProcess, RtlIsCurrentProcess, RtlIsProcessorFeaturePresent, RtlOpenCrossProcessEmulatorWorkConnection, RtlRunOnceExecuteOnce, and Wine's own __wine_dbg_header/_output).
(2) Syscall remap: of ReactOS i386's 296 NT calls (sysfuncs.lst order), 220 have a thunk in Wine's 264-entry ALL_SYSCALLS32 (by name: a generated table). 76 have none, mostly boot, power, profile and driver-admin calls (STATUS_NOT_IMPLEMENTED is enough). Seven of them are calls NOT serves: NtCreateProcess, NtCreateWaitablePort, NtRequestPort, NtGetPlugPlayEvent, NtPlugPlayControl, NtQueryDebugFilterState, NtSetUuidSeed.
(3) Of calls NOT serves, Wine's thunk is a stub for 11: all of LPC (NtConnectPort, NtSecureConnectPort, NtAcceptConnectPort, NtListenPort, NtReplyPort, NtReplyWaitReceivePort(Ex), NtRequestWaitReplyPort), NtCreateThread (ReactOS's i386 kernel32 creates threads with it: CONTEXT32 and INITIAL_TEB), NtRaiseHardError, and NtSetInformationProcess (some classes).
So child 5 (our own thunks) is about 20 calls: LPC with PORT_MESSAGE widening plus the CSR bodies on top, NtCreateThread and NtCreateProcess, and the remainder small.
- 2026-12-23: Open question 1 settled by the design, no owner call needed: Wine's int 0x80 set_thread_area is in its Unix-side ntdll (alloc_fs_sel), which NOT does not run. In NOT, the server delegates x86-64's own 64-bit set_thread_area (syscall 205) into each 32-bit thread at start. The kernel needs no int 0x80 entry; wow64cpu needs no patch.
- 2026-12-23: How wow64cpu gets its 32-bit fs: it reads fs32_sel from RtlCaptureContext's SegFs in 64-bit mode (cpu.c:332), as on Windows, where a thread's fs already holds the TEB32 selector. cs32 and ss32 come from RtlWow64GetThreadContext. So each 32-bit thread must start with fs loaded with its set_thread_area selector, before the 64-bit ntdll runs. That reloads FS_BASE, so anything Linux-side in the process (peload after start, any libc TLS) must not need FS_BASE then; to check in child 3. wow64cpu also looks up __wine_unix_call_dispatcher in ntdll: one of the glue's exports (child 4).
- 2026-12-23: M1 step 1 done: Wine 11's wow64.dll and wow64cpu.dll load in a 64-bit NOT process with every import resolved, and their entry points are there (Wow64LdrpInitialize, Wow64SystemServiceEx, BTCpuSimulate). user/ntwow64 is in the suite: PASS on seven (20261223-211106-d18b). Next: the ReactOS i386 userland (build running), then child 3 (32-bit process creation), which waits on 0201 for the switch into compat mode.
- 2026-12-23: The 32-bit NT call path from the 64-bit side works: ReactOS i386 numbers go through notext's Wow64SystemServiceEx override, into Wine's thunk, then NOT. NtYieldExecution gives 0, NtClose of a bad handle gives STATUS_INVALID_HANDLE, a call with no Wine thunk gives STATUS_INVALID_SYSTEM_SERVICE. ntwow64 PASS in the suite (seven 20261223-213820-0898). ReactOS i386 build, round 3: kusd_clock.h without __int128, resources preprocessed as 32-bit.
- 2026-12-23: 0201 landed (kernel c22878b3). The kernel gives compat-mode threads with CS 0x23 kept everywhere, per-thread selectors, set_thread_area slots 40-42 (selectors 0x143/0x14B/0x153, entry -1), and MAP_32BIT. Next, M1's start sequence, read from Wine 11's process_init and Wow64LdrpInitialize: what our 'kernel' (peload and NOT) must provide.
(a) The PE32 exe mapped low (MAP_32BIT or its own base), and the i386 ntdll from C:\ReactOS\SysWOW64 under 4 GiB.
(b) LdrSystemDllInitBlock: a 64-bit ntdll data export Wine reads through RtlFindExportedRoutineByName. ReactOS's has none: notext's lookup falls back to its own block, filled by peload with the i386 ntdll's handle and entry points.
(c) PEB32 under 4 GiB, given by ProcessWow64Information; WOW64INFO right after it.
(d) TEB32 for each thread within +-2 GiB of TEB64 (TEB64's WowTebOffset), not at TEB64+0x2000, where NOT keeps its scratch pages.
(e) fs loaded with a set_thread_area slot whose base is TEB32, before the 64-bit ntdll runs.
(f) SystemEmulationBasicInformation (62) in NOT.
(g) wow64win.dll exporting sdwhwin32: ours, the win32k thunk table, empty at first.
(h) The i386 ntdll's __wine_syscall_dispatcher and __wine_unix_call_dispatcher (ULONG variables wow64 fills) and KiRaiseUserExceptionDispatcher: a ReactOS i386 ntdll patch, its SystemCall stub jumping through __wine_syscall_dispatcher (SharedUserData->SystemCall pointed there).
(i) The ReactOS amd64 ntdll patch: LdrpInitializeProcess hands an i386 image to wow64.dll's Wow64LdrpInitialize.

2026-12-23 (late): M1's pieces written, not run yet (ae30706):
- (a)-(e), (g): peload's wow64_setup (not/peload.c). Every mapping of a WoW64 process is below 4 GiB (MAP_32BIT),
  so the 32-bit PEB, parameters and NLS pointers reuse the 64-bit ones' strings. TEB32 at TEB+0x4000 (NOT's scratch
  pages are at +0x2000). Our own wow64win.dll with an empty sdwhwin32.
- (h) done differently: notext's RtlFindExportedRoutineByName hands wow64 variables of its own for
  __wine_syscall_dispatcher and __wine_unix_call_dispatcher when a module lacks them. ReactOS's i386 stubs call
  SharedUserData->SystemCall: that is now 0x7FFD0000 (kusd.h), a page peload maps with `jmp dword ptr fs:[0xC0]`.
  That jumps to TEB32's WOW32Reserved, which wow64 sets to wow64cpu's BopCode. No ReactOS i386 syscall patch.
- (i) patch 0047. Patch 0048: the i386 LdrInitializeThunk takes Wine's convention (a CONTEXT pointer, no ntdll
  base) and continues the context itself.
- ros-clangcl's i386 import libraries now go through llvm-dlltool -k. lld-link's /LIB /DEF had dropped every @N,
  so kernel32 found none of ntdll's stdcall imports: build 0154 failed 663 edges that way.
- Test: rulswtest with ROS_SYSWOW64=<i386 system32> runs nthello32 (clang-cl, no CRT, kernel32 only). It must print
  its line and exit 5. The image's C:\windows is a symlink to ReactOS, because Wine's wow64 hardcodes
  C:\windows\system32.

2026-12-23 (night): more of M1/M2, ahead of the first run:
- NOT serves a 32-bit program's CSR calls itself. Wine's wow64 thunks no LPC at all. NtWow64Call (301) takes them
  and runs nt_csr.c with i386's layouts, measured from ReactOS's headers with clang-cl i686.
- notext spells C:\ReactOS\system32 as C:\windows\system32 for Wine's redirection to syswow64.
- Exceptions: patch 0049 sets the amd64 ntdll's Wow64PrepareForException hook (it was there, never set). NOT's
  dispatch keeps r14, the 64-bit stack wow64cpu holds while 32-bit code runs.
- APCs: patch 0050 has the i386 KiUserApcDispatcher take wow64's frame (CONTEXT at 0x14). The exception frame
  needed no patch: record and context pointers match.
- ros-clangcl i386: the 4th build had 40 failed edges, 1082 files, 38 missing; ntdll and kernel32 were among the
  files built. msvcrt (the C++ aliases' GNU form) and gdi32 (chkstk) are fixed in tree.patch. fmin/fmax are left
  (d3dx9, wined3d, gdiplus).
- Still open for M2: 32-bit threads (Wine's NtCreateThread thunk is a stub, and ReactOS i386 kernel32 uses it), a
  32-bit parent's BasepCreateProcess message, 32-bit LPC other than CSR, the win32k table (wow64win), the console
  through con_call.
- 2026-12-24: 12-24 night: nthello32 prints 'hello from 32-bit' (first 32-bit Windows output). Its thread runs, but on the first thread's TEB32: the delegated set_thread_area gets ENOSYS (kernel 0202). Fixes on the way: patches 0052-0055 (TLS list, RtlWow64GetProcessMachines, \\??\\ paths, the ntdll entry); notext's Wow64 context calls; peload's TLS slots, ds/es, low mappings under 0x7FFE0000; NOT's MAP_32BIT mmaps for WoW64, PE32 image sections, NtInitializeNlsFiles' fourth argument. Left: 'Failed to create the implicit act ctx' (0xc0150002) from the 32-bit ntdll
- 2026-12-24: 12-24: rulswtest PASS with ROS_SYSWOW64 on main's kernel (d12f1673): nthello32 prints, its thread has its own TEB32 (0202 done), exit status 5; the 32-bit side's winsxs x86_ assemblies end the act ctx failure. M1 (a 32-bit console program) done
- 2026-12-24: 12-24 early: M2 started. 32-bit cmd.exe /c (rulswtest, information) loads its DLLs (a WoW64 process's 64-bit DllPath is system32 only) and fails in user32's start: its win32k calls now reach NOT (notext table 1 -> NtWow64Call 6, not/w32ksvc32.lst maps all 741 i386 numbers to x64's), and the first, NtUserProcessConnect, gives the i386 USERCONNECT (0x124 bytes, x64's 0x240). The real M2 job: i386 user32 reads win32k's shared area (SERVERINFO, the handle table, the desktop heap's WND/CLS) itself, in i386 layouts, where NOT keeps x64's. Plan: a second, i386-layout view per WoW64 process (as Windows keeps one for its 32-bit user32: there KPTR/KHANDLE fields), the handlers that read client structures knowing c->wow
- 2026-12-25: 12-25: 32-bit Winsock (AFD ioctls widened from i386 layouts, user/ntsock32.c in rulswtest); WoW64 mmap falls back past MAP_32BIT's 1-2 GiB (big reserves); 32-bit faults use the TEB32's stack limits; i386 rtl built /Oy- alone (tree.patch; all-modules /Oy- hung Notepad++/Inno); tests' i386 tree sys32-i or later. ReactOS 0059 (SetEndOfFile: FileAllocationInformation optional): Inno's loader gets past error 87, then 'error 216' creating its .tmp: 0060 + NOT nt_spawn for a 32-bit parent (PEB32 via TEB32 ArbitraryUserPointer, NtCreateThread kind 5 into the pending child, i386 params widened), testing (seven 743e).
- 2026-12-25: 12-25 (later): Inno Setup 6.4.3's 32-bit loader now starts its 32-bit .tmp child, which runs. With /LOG its own log showed three refusals, each fixed: Windows 5.2 (NOT now reports 6.1.7601 SP1 by default; NOT_WINVER=maj.min[.build[.sp]] changes it; both PEB and KUSER_SHARED_DATA and CSR's static data follow it), machine types 'x86' only (ReactOS patch 0061: RtlGetNativeSystemInformation is its own function and answers AMD64 under WoW64), and 'Failed to get path of 64-bit Program Files directory' (registry: ProgramFilesDir and kin seeded when absent). Notepad++ adds ' [Administrator]' to its title from Windows 6 on. Left: FSCTL_GET_OBJECT_ID, SystemInformation 0x49, NtUserCallOneParam 0xfffe000d fail cleanly and Inno goes on.
- 2026-12-25: 12-25: Inno Setup 6.4.3 (innoinst32) PASSES: its 32-bit installer installs, and the installed ISCC.exe compiles a script ('Successful compile'). The last step was NtQueryVirtualMemory's AllocationBase in the program's own image (peload's, anonymous memory split by section): now the image's base, from its PE header, and MEM_IMAGE. Delphi's FindHInstance uses it to find a form's module ('Resource TWizardForm not found').
- 2026-12-25: 32-bit, 12-25: impfix reads PE32 images (peload and image sections, syswow64's DLLs); NOT's own DLLs built i386 by tools/wow32-build.sh (notext.dll without a C runtime: with mingw's msvcrt imported, it and ReactOS's msvcrt, whose HeapCreate it overrides, imported each other and every 32-bit program overflowed its stack; the sound drivers; the 32-bit UCRT forwarders), rulswtest/apps-check WOW32=dir. New apps mpg123x86 (PASS: waveOut and WASAPI tones) and python32. python32's 'math domain error' (random's exp(-0.5)): ReactOS i386 ldexp under clang-cl left one x87 register full per call and returned garbage (patch 0062); _CIfmod/_CIatan2/_CIpow had their arguments swapped (0063). Still open: the i386 ucrtbase's -stub math functions (cbrt, erf, erfc, expm1, log1p, acosh, asinh, atanh; exp2 returns 0) return NaN; seven has no i686 mingw, the wow32 sets are built on plexus.
- 2026-12-25: 12-25: ReactOS patches 0062-0064 built into the i386 set ros-2f40c31-sys32-m (seven job 20261225-151831-1f01): suite PASS; python32 (pyhello and pymath: ldexp, fmod/atan2/pow, cbrt, erf, erfc, expm1, log1p, acosh, asinh, atanh, exp2, exp after _datetime, all ok), putty32, mpg123x86, innoinst32, nppinst32, 7zipinst32 PASS. The 64-bit set with 0064 (ros-2f40c31-sys-q) next: its ucrtbase had the same C99 stubs.
- 2026-12-25: 12-25 evening: the suite's 13 programs built i386 (WOW32's x86/) run in rulswtest, their lines needed as the 64-bit ones', known gaps listed (x86gaps). Fixed on the way: LRESULTs written 4 bytes for WoW64 (poke_lr), hooks in the i386 mirror + GETDESKTOPMAPPING (32-bit CallNextHookEx crashed), GETCLIPBDATA converted (clobbered saved esi/edi: ntwin jumped to 0), overlapped directory watches end in the IO_STATUS_BLOCK32 (and APCs get it), GetComboBoxInfo's i386 size, SetClassLongW's UNICODE_STRING, GetObject's i386 BITMAP/DIBSECTION/LOGBRUSH, window texts in the mirror. Gaps left: regions' complex clip, transparent children, clipboard DIB, LPC (Wine's wow64 stubs), remote threads.
- 2026-12-25: 32-bit, 12-25 evening: ANSI creators' windows of user32's own classes get the i386 A procedure (it was compared against the x64 tables: the Static's and ANSI dialogs' texts reached DefWindowProcW as ANSI); cursors' and icons' PROCMARKHEAD in the i386 mirror (GetClassLong(GCLP_HCURSOR) was 0); SetClassLong's menu name copied into the i386 area; CreateRemoteThread from a 32-bit program into another WoW64 process (Wine's wow64 NtCreateThread is a stub: NtWow64Call kind 5, run on one of the target's threads as x64's). x86gaps left: a 32-bit LPC server (Wine's wow64 stubs NtListenPort/NtAcceptConnectPort/NtReplyWaitReceivePort; programs are LPC clients) and the host-title check (not applicable). pymath now runs for 64-bit python too: amd64's libm_sse2 fmod.asm raised a domain error for fmod(7.5, 2), ReactOS patch 0065 takes musl's fmod.c instead.
- 2026-12-25: 32-bit Direct3D (child 7): Wine 11's d3d DLLs built i386 (tools/wine-build.sh WINE_ARCH=i386) and Mesa softpipe i386 (mesa-build.sh MESA_ARCH=i386) go in the WOW32 set (wow32-build.sh WINE32, MESA32; set wow32-j): tools/ntd3d9-check.sh WOW32=1 PASSES, the 32-bit ntd3d9 draws its red triangle on blue through Wine's i386 d3d9/wined3d on Mesa (job 691d). Its first run took ReactOS i386's GL 1.1: the program runs in system32, which a 32-bit one sees as syswow64, so its DLLs go there. Suite PASS with wow32-j. NOT's unhandled-exception report now walks a 32-bit stack and the PEB32's modules. Also: FSCTL_GET_OBJECT_ID answered (32-bit apps asked). Node's child-process step crashed once in the full round (V8 'Check failed: ptr'), passed 3 reruns: flaky, not 0200's.
- 2026-12-25: 12-25 late: 32-bit Direct3D 8 and DirectDraw (d3d8-ddraw-check.sh WOW32=1) and Direct3D 11 (d3d11-check.sh WOW32=1: device at 9_3 on softpipe, as the 64-bit one) PASS through Wine's i386 DLLs; apps-check dosboxx32 (DOSBox-X's 32-bit build) PASS. Fixed: a 32-bit program's pending AFD/pipe/dirwatch operation no longer writes PENDING into the 64-bit IO_STATUS_BLOCK (it changed the block's Pointer, and wow64's put_iosb copied that PENDING over the 32-bit block the operation's end had already written: ntsock's 32-bit recv failed 2 runs in 3; 0 in 5 since). rulswtest's calc32 waited on Notepad's late last picture (fixed). Left: overlapped LockFileEx from 32-bit programs (no iosb32 yet), 32-bit Direct3D through not-gpu (NOTGPU), 16-bit (M4).
- 2026-12-26: 12-26: 32-bit Direct3D 11 and Direct2D through not-gpu PASS (d3d11-check.sh WOW32=1 NOTGPU=1: feature level 11_0, the triangle read back, d2drect's rectangle; job 25fa): Mesa's i386 virgl (mesa-build.sh NOTGPU=1 MESA_ARCH=i386, wow32-build.sh MESA32G); not-gpu's protocol has only fixed-width fields, so it needed no change. The 32-bit notext keeps RtlFindExportedRoutineByName (Wine's i386 dwrite imports it; d2d1's delay load of dwrite failed without it). ReactOS patch 0066: ucrtbase's C99 fenv functions for real (Mesa's virgl calls them per frame; trees sys-s/sys32-n building). 32-bit Teeworlds (OpenGL) in apps-check PASS.
- 2026-12-26: 12-26: trees with patch 0066 (amd64 sys-s, i386 sys32-n): suite default PASS, suite WOW32 PASS (the two known gaps), 32-bit d3d11+d2d through not-gpu PASS with no fenv stub calls left (jobs 8f6e, 0088, 770a).
- 2026-12-26: 12-26: the 32-bit ntwin's host title now checked (rulswtest: its own picture), PASS: no longer a gap. Done by its criterion: M1-M3 pass in the suite (WOW32 suite PASS on sys-s/sys32-n, job e9e2) and apps-check (32-bit installers 7-Zip, Notepad++, Inno; 32-bit apps incl. Teeworlds and DOSBox-X; 32-bit D3D8/9/11, DDraw, D2D). Left over, own tickets: 0218 (M4, 16-bit) and 0219 (32-bit programs' own LPC ports, the one known suite gap).
- 2026-12-26: open -> done. M1-M3 pass; M4 is 0218, 32-bit LPC 0219
- 2026-12-26: 12-26: Audacity 3.7.3 (wxWidgets, Crashpad) in apps-check: 64-bit PASS. Found on the way: ReactOS 0070 (kernel32's attribute lists were stubs) and 0071 (BuildSecurityDescriptorW said success, gave nothing); NOT: a process's real handle to itself (was -1: Crashpad's handler got it), a pipe's FileNameInformation, NtGdiGetAndSetDCDword/RoundRect/GradientFill/MaskBlt, NtUserSetLayeredWindowAttributes, SystemLogicalProcessorInformation, the ghosting routine; a 32-bit process's ScrollBar/Message classes had x64's procedures. Trees sys-v / sys32-r, WOW32 set wow32-x; suites PASS (5f63, 480d). Audacity 32-bit: 0221.
- 2026-12-27: 12-27: VLC 3.0.21 (apps-check vlc, vlc32). 0072: msvcrt exports eight Vista secure-CRT functions it built but kept back (DLL_EXPORT_VERSION 0x502): wcscat_s, fopen_s... (an import-vs-export sweep over all of VLC's plugins found only these). 0073: GetProcAddress(kernel32, WaitOnAddress/WakeByAddress*) fails as on Windows (KernelBase's there): libvlccore's DllMain found them, skipped its fallback and called InitializeConditionVariable it never looked up (exception at 0 in DllMain, 0xc0000145).
- 2026-12-27: 12-27: Qt 5 (VLC) drew no text: its glyphs go by ExtTextOut into a DIB section, read back at once, and gdi32 batched them (NOT left DC_DIBSECTION out of DC_ATTR). Set while a DIB section is selected; ntpaint checks it.
- 2026-12-27: d3dx9 now in ntd3d9-check (a matrix product, D3DXCreateTexture, D3DXCreateFont text drawn and read back): PASS 64-bit (sys-y, job 20261227-090855-aa72) and 32-bit (sys32-v, wow32-ac, job -091410-1b18): the i386 d3dx9_43 exists since ReactOS 0075. 32-bit wined3d calls NtGdiDdDDICreateDevice/DestroyDevice/CloseAdapter, which get NOT's default 0 (harmless).

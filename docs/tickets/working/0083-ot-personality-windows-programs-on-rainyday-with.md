---
id: 0083
type: umbrella
area: proc
prio: 50
parent:
blocked-by:
owner: rainyday
created: 2026-12-06
summary: RULSW, the kernel doorway for Windows programs: recognises a PE executable at exec and forwards its NT system calls as messages to NOT (0084), which does the work. Nothing NT lives in the kernel beyond that.
---

# 0083 RULSW: Rainyday Unix-Like Subsystem for Windows (an OT personality with the ReactOS userland)

**In one line: RULSW is the doorway, NOT (0084) is the room.** RULSW is
the small kernel part: at exec it sees a PE file (MZ + PE\0\0), marks the
process as an NT process, and forwards that process's NT system calls as
messages to NOT, a userland server. It implements none of them itself.
What Windows keeps in its kernel (the GUI, handles, the registry,
tokens) is NOT's. A bug there crashes NOT, not the kernel: the same deal
as Rainyday's userland drivers. Sections below written before the split
(2026-12-06) describe both; the NT services in them are NOT's.

The name is the owner's (2026-12-06): the WSL pattern mirrored, "[host]
Subsystem for [guest programs]". Unix-like because UNIX and POSIX are
trademarks (and NT's "POSIX subsystem", PSXSS, meant the opposite). Inside
the kernel it stays the OT personality (abi=nt).

RULSW is the working name; the final name is open. Candidates: RULPES,
RULSPE (PE as the file format, which avoids the Windows/NT trademarks),
RUPE, RSPE; word names Awning, Pane, Umbrella, Puddle. Rejected: RULSN and
RULSNT (unpronounceable), PSW/POSIX (a trademark, and NT's PSXSS meant
the opposite).

Owner's idea and direction, 2026-12-06 (drafted by poke-bc from a discussion
with the owner). **Parked: a wish, not scheduled. Don't start it without the
owner's go.**

## Goal

Every Joe's daily Windows app (editors, office-type tools, utilities,
console programs) running on Rainyday as a native NT process. **Not** a goal:
games, FPS, anti-cheat, DirectX performance.

## Decisions already made by the owner

- **Optional.** A build option of the kernel (the OT personality) plus a
  separate userland package (the ReactOS DLLs). A normal or small install
  without it carries zero overhead: no table, no PE loader, no code. Fits
  the profile builds of 0004.
- **No Wine as the base layer.** Wine on Rainyday's Linux ABI works without
  kernel help, and is a fine *test* of the Linux ABI, but Wine plus kernel
  support (ntsync, syscall user dispatch) stacks two translation layers and
  is the most cumbersome. The clean, "native" route is a real OT personality
  with the ReactOS userland. (ReactOS itself imports many of Wine's higher
  DLLs, so Wine's work still comes along, without Wine's Unix layer.)
- **GUI out of the kernel.** NT's win32k-in-kernel is a design flaw (little
  real performance gain). Here win32k becomes a userland server, like
  Rainyday's drivers, with panorama (or any display server) behind it.
- **Licensing is not a concern.** As everywhere in Rainyday (PROVENANCE.md):
  link to sources, people build from source.
- It may also help ReactOS: their userland on a second, independent kernel
  shows bugs their own kernel hides.

## How processes are told apart

- At exec, by file format: `\x7fELF` -> Linux personality; `MZ` + `PE\0\0`
  -> OT personality. The loader sets the process's personality.
- Every syscall dispatches via the current process's table
  (`current->abi->table[nr]`); numbers overlap between Linux and NT, so never
  by number. (FreeBSD sysentvec, illumos brands, WSL1 pico processes.)
- The OT personality also decides what a process gets at creation: handle
  table instead of fds, PEB/TEB, NT address-space layout, no fork
  (CreateProcess semantics).
- Open design question: crossing over (a Linux shell starting a .exe and
  the reverse), and what is inherited across that exec.
- Mixed processes (PE code making NT syscalls inside a Linux process, the
  Wine case) are out of scope for this route.

## Steps, roughly in order

1. OT personality as a build option: a per-process syscall table, an NT
   object manager core (handles, events, sections, files, processes,
   threads), all stubbed outside the build profile.
2. PE loader (PE32+, then the 32-bit question below).
3. Generate the NT syscall table from ReactOS's own syscall list
   (sysfuncs.lst / the generated stubs) so ReactOS's ntdll runs unmodified.
4. ReactOS ntdll + kernel32 + the console subsystem: console programs
   first. Test material: pxx already builds Windows programs (`--os=nt`).
5. **The 32-bit question, to decide early.** ReactOS is mature mainly on
   i386; its amd64 build lags. Either (a) follow or help ReactOS amd64, or
   (b) give Rainyday 32-bit NT processes under the 64-bit kernel (WoW64
   style: compat-mode code segments, a 32-bit syscall entry), which also
   opens the huge body of older 32-bit Windows software.
6. win32k as a userland server (windows, GDI, input) behind a display
   server; then user32/gdi32 from ReactOS against it.
7. Later, maybe: NT drivers in userland, in Rainyday's driver model.

## Prior art

Longene / Linux Unified Kernel (NT personality in Linux, ~2006-2014, dead),
ReactOS, Darling (macOS on Linux), FreeBSD's Linuxulator, illumos LX zones,
WSL1, Linux ntsync (6.14) and Syscall User Dispatch (5.11), NDISwrapper,
loadlibrary.

Done when (if it is ever picked up): a console PE program (pxx `--os=nt`)
runs under the OT personality with ReactOS's unmodified ntdll and kernel32,
on the gcc and pxx kernels; and a kernel built without the option is
byte-for-byte free of it (make check-units).

## Open design questions (rainyday session, 2026-12-06; the owner's answers inline)

1. **Keep the kernel part small** (the assurance goal: a ~4k-line core,
   checked twice). In the kernel only: the per-process syscall table, NT
   sections and mappings, threads and waits, exception delivery. The
   object namespace, the registry, tokens and ACLs, completion ports,
   window messages: in a userland "NT server" the kernel forwards to, as
   win32k already is. Slower per call; CPU cost is not what we optimize.
2. **Which DLLs.** ReactOS's own low layer (ntdll, kernel32, user32,
   gdi32, win32k) aims at Server 2003; everyday apps now want Windows 7
   to 10 APIs. Modern Wine builds its DLLs as PE modules; only ntdll and
   win32u cross to Unix. A middle route: our own ntdll and win32u on the
   OT personality and the win32k server, with Wine's PE DLLs above them
   (Wine's Unix layer unused). ReactOS's DLLs the alternative; pick by
   which runs real apps. **Owner: forking and patching that code is fine,
   even a plus** (unlike drivers, where we don't patch unless we must):
   take the source and patch where needed.
3. **32-bit.** Plan for WoW64-style 32-bit processes, but start with
   64-bit console programs (pxx `--os=nt`). Owner: same answer as 2,
   patch ReactOS/Wine where needed.
4. **The yardstick: Wine on Rainyday's Linux ABI**, with no kernel work.
   If this route doesn't, in time, run more apps or run them better,
   users will pick Wine. Owner: easily tested; to be asked of the
   session with the Intel SBC.
5. **Size.** WSL1 took a Microsoft team years (Linux syscalls only, no
   GUI). Owner: that was before AI assistance, and built on top of the
   Windows kernel, with its own limits; not a reason to hold back.


## Design: the split at the entrance, and nothing on minimal kernels (2026-12-06)

The owner: no Linux syscall gets decorated with conditionals; split
early. And no ABI machinery at all on minimal kernels (ESP32, small
profiles): that is the biggest split.

- **A build option, CONFIG_RULSW, a unit** (whole files; stubs in the
  header; no #if CONFIG_ in .c files, as make check-units enforces).
- **With it:** each process carries an ABI pointer; the syscall entry
  makes one indirect call, `current->abi->dispatch(tf)`. The Linux table
  (324 handlers, the switch in syscall.c) stays as it is.
- **Without it:** there is no pointer in struct proc (the field exists
  under the option, in the header) and abi.h's inline stub calls the
  Linux dispatcher directly: not an indirect call, not a branch, zero
  bytes. The ESP32 and small x86 profiles build exactly as today.
- **The other hooks**, each one call through the same header (stubbed to
  the Linux path without the option): exec (the format table: ELF, #!,
  PE), fault and exception delivery (signal or NT exception), the
  asynchronous delivery (signal or APC), process exit. About five spots.
- **Starting a PE:** exec sees MZ and runs a userland loader (as Linux's
  binfmt_misc): the kernel never parses PE.
- **Shared kernel services:** the NT side reaches memory, threads and
  files through a narrow internal interface: the same functions the
  Linux syscalls call underneath. Linux code never knows NT exists.

## Estimate (rough, not counted)

RULSW, all in its own files behind the option: about 1,500-2,500 lines.
- entry split and the ABI table: ~50
- PE start (MZ at exec, hand-off to the userland loader): ~150
- forwarding: an NT call becomes a message to NOT (0084), the thread
  waits for the reply: ~400-600
- remote operations NOT needs on a client: map memory into it, create a
  thread in it, get/set a thread's registers, suspend/resume: ~600-1,200
  (ptrace and process_vm_readv exist already: part of this is there)
- NT exceptions and APCs into user code (KiUserExceptionDispatcher,
  KiUserApcDispatcher): ~300

First milestone, with NOT: a console PE that writes "hello" and exits
(the entry split, PE start, forwarding; from NOT only processes, files,
the console). Tested together with 0084 throughout.


## Plan (2026-12-06, the owner's go: implement)

Layers: Windows apps / Wine's higher DLLs / ReactOS's low libraries
(ntdll, kernel32...) / RULSW (kernel: recognises, forwards) / NOT (0084:
our own lean userland server, leaf parts borrowed).

**The mechanism that keeps the kernel small: delegated system calls.**
An NT process's syscall is a message to NOT (the thread waits). NOT
answers either "done, status S" or "run this Linux system call in your
own context, tell me what it returned" (and then answers again). So
NtWriteFile becomes write(fd, buf, n) on the client's own buffer,
NtAllocateVirtualMemory an mmap in the client, NtCreateFile an openat
whose fd lands in the client. Data never passes through NOT; the kernel
needs no remote mmap, no remote open: only forwarding and delegation.

**The channel:** /dev/rulsw (one NOT server, CAP_SYS_ADMIN to open), read
for requests and written for replies, as /dev/usb-host is for rumpusb.
A request: pid, tid, NT syscall number, the argument registers and the
stack arguments; NOT reads and writes pointed-to memory with
process_vm_readv/writev.

**Entering NT mode:** a PE never reaches the kernel's ELF loader. exec
sees MZ and runs the userland loader (an ELF, /usr/lib/not/peload: as
binfmt_misc); it maps the PE and its DLLs, builds TEB/PEB, and makes one
Linux call, rulsw_enter, that switches the process's ABI to NT (and
registers it with NOT); from then on its syscalls go to NOT.

Milestones (each: tests on gcc and pxx kernels in QEMU, then the NUC):
- **M0, the plumbing.** CONFIG_RULSW unit; the ABI split at the entry
  (nothing without the option); /dev/rulsw; forwarding; delegation;
  rulsw_enter. Test: user/rulswtest, a Linux program that enters NT mode
  and makes raw NT syscalls (NtWriteFile to stdout, NtTerminateProcess),
  served by not's first version. No PE yet.
- **M1, a PE.** peload: maps a PE32+ console program, TEB/PEB minimal,
  gs base; a test PE making raw syscalls; MZ at exec runs peload.
- **M2, ReactOS's ntdll and kernel32.** Their x64 DLLs (from the ReactOS
  x64 image pxx uses) unmodified; KUSER_SHARED_DATA, process parameters,
  LdrInitializeThunk; NOT grows the calls they make (unimplemented ones
  logged by name). Done when a console hello (pxx --os=nt, mingw) runs.
- **M3, threads and exceptions.** NtCreateThreadEx (a delegated clone),
  waits and events, KiUserExceptionDispatcher, APCs.
- **M4, GUI basics in NOT.** win32k's calls (NtUser*, NtGdi*): windows,
  message queues, input, painting on a borrowed rasterizer, shown through
  the framebuffer or panorama.
- **M5, apps.** Wine's higher DLLs over ReactOS's low ones; everyday apps.

NT syscall numbers: ReactOS x64's (its ntoskrnl sysfuncs.lst order),
since its ntdll is what we run unmodified.

## Log

- 2026-12-06: opened, parked (the owner's wish, via poke-bc's draft; not scheduled).
- 2026-12-06: named RULSW by the owner (via poke-bc); the kernel side stays "the NT personality" (abi=nt).
- 2026-12-06: RULSW is the working name, the final one open; the candidates noted (owner, via poke-bc).
- 2026-12-06: open design questions added, with the owner's answers (patching ReactOS/Wine is fine; Wine yardstick to test; size estimate pre-AI).
- 2026-12-06: Owner: build ReactOS's userland and Wine's DLLs with gcc or whatever compiler they prefer; compiling them with pxx is a later note for pxx, not a prerequisite. Not started (tokens short).
- 2026-12-06: Owner: likes the userland NT design (NT 3.51 style: the NT services and win32k in userland servers, a minimal kernel part); design question 1 is decided that way. Name: the owner's gut says "Not NT", NOT, as a candidate next to RULSW (final name still open).
- 2026-12-06: Owner: two distinct projects. RULSW (this ticket) is the kernel side only: PE processes recognised, their NT calls forwarded as messages. NOT ("Not NT", ticket 0084) is the userland server that implements them. Where this ticket describes NT services, they belong to NOT.
- 2026-12-06: summary rewritten with the owner: RULSW the doorway (kernel), NOT the room (userland).
- 2026-12-06: the design of the split (no ABI pointer or indirect call without CONFIG_RULSW: ESP32 and small profiles untouched) and the estimate, ~1.5-2.5k lines.
- 2026-12-06: Owner's layering (2026-12-06): RULSW the kernel; ReactOS's standard low libraries (ntdll, kernel32 core, ...) as the userland on top of it, unmodified where possible (the truest test of RULSW's syscalls); Wine's higher DLLs on top of those (as ReactOS itself does); NOT the server underneath, built largely from Wine's wineserver + win32u (0084).
- 2026-12-06: the owner: plan it and implement. Plan above (delegated system calls; M0-M5). Working.
- 2026-12-06: open -> working. the owner's go; plan M0-M5 in the ticket
- 2026-12-06: M0 done: CONFIG_RULSW unit (rulsw.c, rulsw.h stubs; in pc.mk): the hook at the top of syscall.c's dispatch() (rulsw_on(): a field read with the option, 0 without: a kernel built without it has no RULSW symbol and no field), /dev/rulsw (10,249; CAP_SYS_ADMIN; one NOT), forwarding with the waiter on the thread's kernel stack, delegation (syscall_run: the Linux dispatcher; execve, clone, fork, vfork, clone3, rt_sigreturn refused), prctl(PR_RULSW_ENTER) (ENXIO without NOT), exec leaves NT mode, a killed waiter leaves (RULSW_GONE to NOT), NOT gone: STATUS_UNSUCCESSFUL. Messages: include/uapi/rainyday/rulsw.h. NOT M0 in not/ (not.c; ReactOS's call table not/sysfuncs.lst -> ntnames.h, numbers checked against ReactOS x64 ntdll's stubs). tools/rulswtest.sh: user/rulswtest enters NT mode, raw NT calls with ntdll's stub convention: NtWriteFile delegated (status 0, iosb 32), bad handle 0xc0000008, NtYieldExecution not implemented (logged by name), bad buffer 0xc0000185, NtTerminateProcess exit 42: PASS on gcc and pxx kernels; disktest still passes. To do: add rulswtest to regress.sh (it was running). Next: M1, peload and a PE.
- 2026-12-06: M1 done: not/peload.c maps a PE32+ (at its base, else anywhere with its DIR64 relocations), sections' protections, a TEB (Self, StackBase/Limit, ClientId, the PEB) and PEB (ImageBaseAddress), a 1 MiB stack, gs at the TEB, prctl(PR_RULSW_ENTER), and jumps to the entry with the PEB in rcx (its return: NtTerminateProcess with eax). Exec of a file starting with MZ runs /usr/lib/not/peload as its interpreter (proc.c's shebang(), rulsw_pe_interp; nothing without the option). user/ntraw.c, built with mingw (now installed on plexus, with lld): no imports, raw NT calls; run directly and through peload, and relocated (PELOAD_RELOCATE=1): TEB, PEB, image base ok, exit 7. rulswtest PASS on gcc and pxx kernels. Next: M2, ReactOS's ntdll and kernel32 (imports through ntdll's LdrInitializeThunk).
- 2026-12-06: M2 done: ReactOS's own x64 ntdll.dll and kernel32.dll (unmodified, from its ISO) load and initialize on Rainyday; user/nthello.c (mingw, imports only kernel32) prints through GetStdHandle/WriteFile and ends with ExitProcess(3). peload: ntdll mapped, KUSER_SHARED_DATA at 0x7FFE0000, NLS tables, PEB as MmCreatePeb fills it, normalized process parameters (Windows paths: C: = NOT_ROOT/c, Z: = /; command line, environment, std handles 4/8/12), then LdrInitializeThunk(ctx in r9, ntdll's base as SystemArgument1) returning into the entry. Kernel: the TEB (gs base) in each request; int 0x2d (NT's debug service, a #GP here) forwarded like a system call (rulsw_trap; NOT prints ReactOS's DbgPrint as 'ros:' lines). NOT split into files (not.c loop/table/delegation/handles; nt_proc, nt_mem, nt_file, nt_sync, nt_csr, nt_reg): virtual memory (reserve/commit/decommit/release, query via /proc/PID/maps), files (case-insensitive NT names, delegated openat with the path below the client's rsp), image sections (laid out by NOT, not relocated: STATUS_IMAGE_NOT_AT_BASE, ntdll relocates), events and pending waits (timeouts by poll), the CSR server's connects (BASESRV static data; CONSRV hands out the std handles), registry: no keys. Bad buffer now 0xc0000005 (EFAULT -> STATUS_ACCESS_VIOLATION, as NT). rulswtest PASS on gcc and pxx kernels (M2 needs ReactOS's files: ROS_SYSTEM32 or ROS_ISO, else skipped and said). Still not implemented (non-fatal): keyed events, NtQueryDebugFilterState, CSR console lang id (2/593), basesrv exit notice (1/3). Next: M3, threads, exception dispatch (KiUserExceptionDispatcher), APCs, NtContinue.
- 2026-12-06: M2's leftovers done: keyed events (NtCreate/Open/Wait/ReleaseKeyedEvent: a wait and a release on a key meet, whichever first waits; timeouts), NtQueryDebugFilterState (errors print, as NT's default; NOT_DEBUG=all: everything), CSR BasepExitProcess (1/3) and ConsolepGetLangId (2/593, en-US), NtQueryDirectoryFile (NOT lists the directory; NT wildcards, case-insensitive; classes 1 2 3 12 37 38) so ReactOS's implicit activation context builds from winsxs/manifests (now in the harness's tree). Fixed: a delay (a wait on no objects) ended by any NtSetEvent. rulswtest now fails on any 'not implemented' (but M0's deliberate NtYieldExecution) and on ReactOS 'Failed' prints: PASS on gcc and pxx kernels, nthello's run clean.
- 2026-12-06: M3 done. Kernel: three replies more (rulsw.h): RULSW_CONTINUE (the thread goes on from an NT CONTEXT: NtContinue's core), RULSW_GETCTX (its registers as a CONTEXT into its memory), RULSW_THREAD (a thread of the process from a CONTEXT, gs = its TEB, in NT mode); CPU exceptions of NT processes forwarded (RULSW_NR_EXCEPTION; NOT continues to the dispatcher or says no: the signal). The CONTEXT load/save is the sigreturn path's (iretq, FXSAVE image, sanitized). NOT (nt_thread.c): exceptions into ntdll's KiUserExceptionDispatcher (its frame below rsp; codes from the vector; int3 at the instruction; second chance: the process ends with the code), stack growth (a fault in the reserved stack commits down to it), NtContinue, NtCreateThread (TEB, NT's start APC frame to LdrInitializeThunk, the clone parked on NtTestAlert's syscall with RULSW_NR_THREAD_START until resumed), NtResume/SuspendThread (unstarted ones), NtTerminateThread (itself; the last one ends the process), thread handles waitable and their exit codes, ThreadAmILastThread, APCs (NtQueueApcThread; delivered at NtTestAlert, NtContinue(TRUE), alertable waits and delays: KiUserApcDispatcher's frame), NtGetContextThread (itself), CSR BasepCreateThread. user/ntm3.c (kernel32 only): AV/int3/RaiseException caught by a vectored handler and continued (rbx kept), CreateThread + wait + exit code 10, a 512 KiB stack array on a thread (26 growth steps), APC to itself (SleepEx) and to an alertable sleeper, unhandled crash exits 0xC0000005. rulswtest PASS on gcc and pxx kernels. Not yet: another thread's context/suspend/termination, NtTerminateProcess(0) killing the others (exit_group follows anyway), cross-process threads. Next: M4.
- 2026-12-06: M3 finished: another thread's registers and life. Kernel: RULSW_INTERRUPT (NOT names a thread; on its way back to user mode, at the latest the next tick, it comes by with RULSW_NR_INTERRUPT and is held as long as NOT says: user_return's hook, nothing without CONFIG_RULSW) and RULSW_SETCTX (registers loaded, the thread stays in its call). NOT: per-thread operations (get/set context, terminate) run once it is stopped: held (interrupted, or in its own NtSuspendThread), parked before its start (on its start CONTEXT), or in a wait NOT holds (on that call, marked busy so the wait is not answered meanwhile); NtSuspendThread of a running thread, NtGet/SetContextThread of another, NtTerminateThread of another (spinning or waiting), NtTerminateProcess(0) ends all others; calls that go (RULSW_GONE) leave no thread holding them. ntm3 adds: a spinning thread (no system calls) suspended and still, its rip read in its loop, set to ExitThread(77), resumed; terminated while spinning (88) and while waiting (89); a waiting thread's context read and its wait then ending (90); ExitProcess with a thread spinning. rulswtest PASS on gcc and pxx kernels; now in regress.sh. ESP32 profile: builds and runs (esp32-hello) with no RULSW symbol, as microvm; its build had broken on __NR_open_tree_attr (6794938, keyrings): xtensa's unistd.h given 467-469. Left for process creation (M5 or its own step): threads in another process, NtTerminateProcess of another process. A thread inside a blocking delegated Linux call (a console read) stops only after it.
- 2026-12-07: Owner 12-07: M4 = NOT's own win32k for ReactOS's unmodified user32/gdi32 (a rewrite against ReactOS's interface; Wine's win32u route declined). See 0084.
- 2026-12-10: M4 done (0084 closed): NOT's own win32k runs ReactOS's GUI programs (calc, wordpad, mspaint, regedit, explorer, taskmgr...) and PuTTY on X11, Wayland and the test backend; also Winsock, consoles on terminals (telnet, ping, ftp), the host's clipboard and keyboard layouts. Leftovers: 0091. Next: M5.
- 2026-12-10: M5 broken down after a survey (13 ReactOS programs in rulswtest's APP mode, with services.exe and lsass). Windows came up for dxdiag, mplay32, mmc, devmgmt, eventvwr, winver, osk and fontview; control and mshta showed nothing; cscript found no .js engine; msiexec asserted in user32; sound, devices, RPC services, fonts and 3D are missing. Tickets: 0097 (msiexec assert), 0098 (COM/script registration), 0099 (services, RPC/DCOM), 0100 (UCRT, VC++ 2015+ runtime), 0101 (sound), 0102 (HTTPS), 0103 (AddFontResource), 0104 (3D), 0105 (device tree), 0106 (an everyday-app acceptance set).
- 2026-12-18: Paused 12-18 (owner via poke: out of tokens; resume when the owner says so). State: app round 4 done (0161, 0162; 5c4bdb1), nothing running, tree clean. Default DLLs: /scratch/rainyday/ros-patched (patches up to 0036), previous set ros-patched-pre0162. Next: 0153, DOSBox-X's DirectDraw/D3D9 stall; nothing started on it. Rules since 12-17: every job under chrt -i 0 nice -n 15 with a memory cap and timeout -k 5; at most 2 threads (VMs are -smp 2); batch work into long unattended runs.
- 2026-12-27: Full apps-check on sys-y + sys32-v (ReactOS through 0075), wow32-ab, kernel 0202: all 36 PASS (64- and 32-bit, DOS, Win16, installers; audacity32 back in; node passed too). Jobs 20261227-063246-d412, -063249-f744.

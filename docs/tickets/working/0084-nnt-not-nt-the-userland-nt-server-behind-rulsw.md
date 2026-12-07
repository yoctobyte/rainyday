---
id: 0084
type: research
area: proc
prio: 50
parent:
blocked-by: 0083
owner: rainyday
created: 2026-12-06
summary: NNT, "Not NT": what Windows runs in its kernel, moved to a userland server. Above all the GUI (win32k: window manager, GDI drawing, input, message queues), plus the NT bookkeeping (handles, object namespace, registry, tokens). RULSW (0083) forwards the calls to it.
---

# 0084 NNT (Not NT): the userland NT server behind RULSW

**In one line: NNT is what Windows runs in its kernel, moved out to a
userland server.** Since NT4 Windows runs its GUI inside the kernel
(win32k.sys: the window manager, GDI drawing, keyboard and mouse input,
message queues); NT 3.51 had it in a user process (csrss). NNT goes back
to that, and also holds the NT bookkeeping Rainyday's kernel has no
reason to know: handles and the object namespace, the registry, security
tokens. RULSW (0083) is the doorway that forwards Windows programs'
calls here; NNT is the room.

What and why.

Done when: 

A separate project from RULSW (0083), by the owner's word (2026-12-06):
**RULSW is the kernel side, NNT the userland side.** The kernel only
recognises PE processes and forwards their NT system calls as messages;
NNT is a userland server (like Rainyday's userland drivers, and like NT
3.51's csrss) that implements them: object namespace, handles, registry,
tokens, completion ports, and win32k (windows, GDI, input) behind a
display server. ntdll and win32u talk to it through RULSW; above them
ReactOS's or Wine's DLLs (forked and patched freely; built with gcc or
their own compiler; pxx later).

Started 2026-12-06 with 0083 (the owner's go); plan in 0083.

Done when (if picked up): a console PE program runs with its NT calls
served by NNT through RULSW's forwarding.


## Estimate (rough, not counted; 2026-12-06)

From scratch: 150,000+ lines, most of it the GUI. Forked: about
10,000-20,000 lines of our own, because two existing pieces match NNT
almost exactly (forking and patching them is fine, the owner):
- **wineserver** (~40k lines of C): already an NT object server in
  userland: handles, the object namespace, processes, threads, waits,
  the registry, files, completion ports, the window tree, message queues.
  NNT's core.
- **Wine's win32u** (~100k lines): Wine's win32k: window management,
  GDI, input. NNT's GUI half, with a display-server backend of ours
  (panorama or any Wayland compositor).
Our own code: taking calls from RULSW instead of Wine's protocol, the
remote operations through RULSW, the display backend, glue.

ReactOS's win32ss (~300k lines) and its other servers are the
alternative source; pick by what runs real apps (0083's question 2).

First milestone with 0083: a console PE that writes "hello" and exits:
only processes, files and the console from NNT, no GUI.

## Log

- 2026-12-06: opened.
- 2026-12-06: split from 0083 by the owner: RULSW the kernel (forwards), NNT the userland server. Parked.
- 2026-12-06: summary rewritten with the owner: RULSW the doorway (kernel), NNT the room (userland).
- 2026-12-06: estimate added: forked from wineserver + win32u, ~10-20k lines of our own (150k+ from scratch).
- 2026-12-06: Owner's layering: RULSW kernel, ReactOS's low libraries, Wine's higher DLLs; NNT was meant to be our own, but wineserver + win32u already are that server in userland: reuse them (forked, patched), our own code the glue. NNT must answer ReactOS's ntdll's syscalls (its table), not Wine's protocol.
- 2026-12-06: Owner: wrapping Wine's server behind a translator is a wrapper around a wrapper. Direction now: NNT our own, lean, built from NT semantics; borrow leaf components only (Wine's DIB engine/rasterizer, region code, FreeType for fonts) as libraries, not wineserver's protocol. Basics small (objects, sync, files, console ~3-5k lines; a basic window manager and messages ~5-10k; GDI basics on a borrowed rasterizer ~5k glue); the compatibility long tail grows per app. DirectX is not NNT's (separate DLLs: Wine's wined3d/DXVK onto Vulkan/GL).
- 2026-12-06: started with 0083 (plan there): our own lean server in nnt/; M0 serves NtWriteFile and NtTerminateProcess by delegation.
- 2026-12-06: open -> working. with 0083
- 2026-12-06: M0: nnt/nnt.c serves NtWriteFile/NtReadFile (delegated read/write on the client's buffer, IO_STATUS_BLOCK written back with process_vm_writev), NtClose, NtTerminateProcess (delegated exit_group); handles 4/8/12 = fds 0/1/2 for now; the rest STATUS_NOT_IMPLEMENTED, logged by name.
- 2026-12-06: M3's waits completed, in NNT (owner 12-06: Unix kernel first; a kernel ntsync only as a possible build option, ticket 0085). Objects are NNT's (struct obj, refcounted by handles): events, mutants (recursive, owner, abandoned when the owner thread or process goes: STATUS_ABANDONED_WAIT_0), semaphores (limit), timers (notification and synchronization, periodic, their APC queued to the setting thread); named in \\BaseNamedObjects (NtOpenDirectoryObject now answers it), found case-insensitively from any process, OBJ_OPENIF giving STATUS_OBJECT_NAME_EXISTS (0x40000000: kernel32 compares exactly that). NtOpen*/NtQuery* of each, NtPulseEvent, NtSignalAndWaitForSingleObject, NtDuplicateObject (within the process; files not yet). Waits are checked across processes, first come first served. The time page (KUSER_SHARED_DATA) was a private copy filled once at start: GetTickCount and GetSystemTimeAsFileTime stood still. Now NNT keeps /run/nnt-kuser current (its loop wakes every 16 ms at most) and peload maps it read-only (a private copy without NNT); kusd.h holds both sides. ntm3 adds the objects' cases and the clock moving; rulswtest PASS on gcc and pxx.
- 2026-12-06: Time from the time-stamp counter (owner 12-06: the tick page is outdated; keep unpatched ReactOS working too). NNT measures the counter against CLOCK_MONOTONIC (Rainyday's own clock is that counter on a fixed scale), publishes the mapping at KUSER_SHARED_DATA+0xF00 (nnt/kusd_clock.h: seqlock, ns = ns0 + (tsc - tsc0) * mult >> 32, plus the wall clock's offset), re-anchors each second continuously (slewed, never back; > 1 ms off: dropped and measured again); the page's tick fields stay updated (16 ms) for unpatched ReactOS and programs that read them. First ReactOS patch: nnt/reactos/0001 (kernel32's GetTickCount, GetSystemTimeAsFileTime, GetSystemTime, GetLocalTime, QueryPerformanceCounter/Frequency at 10 MHz, GetSystemTimePreciseAsFileTime, a stub before), each falling back to ReactOS's way; tools/ros-build.sh builds it with gcc at the ISO's commit (0db2415) to /scratch/rainyday/ros-patched. peload's DllPath fixed to CreateProcess's order (the program's directory first), which also lets a patched DLL sit beside a program. ntm3 checks the mapping against QueryPerformanceCounter (within 50 us, never back, finer than 1 ms); rulswtest runs ntm3 with ReactOS's kernel32 (system time in ticks) and, if built, with the patched one beside it (steps under 1 ms). PASS on gcc and pxx.
- 2026-12-07: Real programs: ReactOS's own console tools (MSVC-built, from the ISO). hostname, sort, find, tree, attrib, where now run correctly (in rulswtest, output checked). The registry (owner 12-07: reuse a contained piece if any, else text files for debugging; Wine's registry and ReactOS's cmlib are not contained, so Wine's text format with our own code): nnt/nt_reg.c, one tree in memory, $NNT_REG (/var/lib/nnt) machine.reg and user.reg, written back a second after a change or on NtFlushKey, volatile keys never; NtOpenKey(Ex)/CreateKey/QueryValueKey/EnumerateValueKey/SetValueKey/DeleteValueKey/DeleteKey/QueryKey/EnumerateKey/FlushKey, notifications accepted and never signaled; seeded from ReactOS's hive*.inf by tools/ros-reg.py (nnt/registry/, 1452 + 283 keys); the machine's name and DNS host/domain from Linux as volatile keys. Other fixes found by the programs: info-class arguments read as 64 bits (garbage above; now 32), the std handles' device type from what the fd is (file, pipe, null, terminal; was CONSOLE, which GetFileType calls unknown, so msvcrt dropped stdin), console code pages (CSR 575 get / 576 set: an earlier decode was one off), UTF-8 (65001) by default since the handles reach a Linux terminal, NtQuerySystemTime, NtOpenSection (named sections: not found yet), NtOpen/QuerySymbolicLinkObject (C:, Z:), FileNameInformation, FileFsVolumeInformation, the environment (Windows' standard variables, Path with Linux's PATH as Z:\...), the time page updated once a tick (as NT). user/ntreg.c tests the registry through ntdll (advapi32 needs user32). The wall now: advapi32 -> rpcrt4 -> ws2_32 -> user32, whose initialization makes win32k calls (4346 first): almost every real program needs advapi32, so user32's start (NtUserProcessConnect and the shared info) is the next step, i.e. M4's beginning. fc, xcopy, reg, cmd stop there.
- 2026-12-07: Owner 12-07, M4's direction: not Wine's user32/win32u (option 2 out). NNT gets its own window manager, a plain rewrite against ReactOS's win32k interface (NtUser*/NtGdi* as ReactOS x64 numbers them, its shared structures as its user32 reads them), so ReactOS's user32 and gdi32 run unmodified; leaf parts (font rasterizing, a 2D rasterizer) may be borrowed. First step: user32's initialization without windows (unblocks advapi32, so most console programs).
- 2026-12-07: M4 begun (owner 12-07: NNT's own win32k against ReactOS's interface). nnt/nt_w32k.c: win32k's calls by number from 0x1000 (nnt/w32ksvc.lst, from ReactOS's w32ksvc64.h); the shared area user32/gdi32 read directly ($NNT_WIN32K, /run/nnt-win32k: SERVERINFO with metrics and classic colours, USER's handle table, GDI's), mapped read-only into each GUI process at its first call, inner pointers as server addresses with ulSharedDelta as Windows; NtGdiInit, NtUserProcessConnect, NtUserInitializeClientPfnArrays. That is all user32's and gdi32's DllMains need: advapi32 (-> rpcrt4 -> ws2_32 -> user32) loads, so fc, xcopy, reg and cmd now run (in rulswtest: fc's diff, xcopy's copy, reg query from NNT's registry, cmd's copy/ren/dir/type/del). Structure layouts: nnt/w32k_layout.h, generated by tools/w32k-layout.sh from ReactOS's own headers (a probe with user32's/gdi32's compile lines and -g, read with gdb). Also: NtSetInformationFile (times, rename, delete on close, position, end of file), FileAttributeTag and position queries, thread tokens (none), process tokens declined until NNT has tokens (HKCU is .DEFAULT). The console code page is OEM's 437 again, as Windows: UTF-8 (65001) broke xcopy (WideCharToMultiByte refuses a default character for UTF-8, as on Windows with chcp 65001); NNT draws 437 as UTF-8 when writing to a terminal (the console's job), files and pipes get Windows' bytes. Console calls (OpenConsole, Get/SetMode, WriteConsole) declined until there is a console object.
- 2026-12-07: Owner 12-07, M4's display side: NNT is its own window manager (win32k); below it a display backend behind an interface made from the start. Backends: Wayland, each top-level window its own surface (xdg_toplevel/xdg_popup), and X11 (as a client: still very much alive), both wanted; NNT owning the screen itself (DRM/fb) optional; a 'whole desktop in one window' mode not wanted. Later: a private panorama protocol (positioning, global coordinates, pointer capture) on top of the Wayland backend.
- 2026-12-07: Owner 12-07: A ('whole Windows desktop in one window') not now, but may be a later option. Owner's question on drawing child windows into their top-level's pixels: a child larger than its parent. Answer: Windows itself clips a WS_CHILD to its parent's client area, always, so it cannot show outside it; what can (menus, tooltips, dropdown lists, owned dialogs) is WS_POPUP, a top-level of its own (owned, not a child), so it gets its own backend window. Rule in the backend interface: every window whose parent is the desktop is a backend window; WS_CHILD never is. To test early: a child larger than its parent (clipped), a combo box's dropdown and a menu past the owner's edge (their own windows).
- 2026-12-07: M4 step 1, win32k's callbacks into user mode (NT's KeUserModeCallback), in NNT only, no kernel change: the waiting win32k call's context saved (a copy kept by NNT), the argument buffer and a UCALLOUT_FRAME below the stack pointer, the thread on to ntdll's KiUserCallbackDispatcher (PEB->KernelCallbackTable[api]); NtCallbackReturn hands the result to what the first call does next, which ends it (its context back, the value in rax) or calls back again; nested callbacks stack per thread. user/ntcb.c in rulswtest through NNT's test routine (NtUserCallOneParam 0x7E57, only with NNT_TEST): 5! by callbacks five deep, the caller's nonvolatile registers kept, a callback's plain return gives its status, fifty in a row, NtCallbackReturn without a callback refused. gcc and pxx kernels.
- 2026-12-07: M4 steps 2-4 (window objects, classes and windows, messages): nnt/nt_win.c. The desktop's heap in the shared area (first fit, NNT's own block list) holds ReactOS-layout objects user32 reads directly: DESKTOPINFO and the desktop window, CLS (with extra bytes), WND (with extra bytes, its text as strName), each GUI thread's THREADINFO (a name only: user32 compares it) and CLIENTTHREADINFO (the queue bits); USER's handle table entries (generations, nb_handles); the TEB's CLIENTINFO filled at a thread's first GUI call (desktop, deltas, ppi). Calls: NtUserRegisterClassExWOW (user32's own system classes register too), NtUserGetClassInfo, NtUserCreateWindowEx (defaults, the classic frame's extended styles, WM_NCCREATE / WM_NCCALCSIZE / WM_CREATE / WM_SIZE / WM_MOVE through the window-procedure callback, CREATESTRUCT packed as ReactOS's PackParam), NtUserDefSetText, NtUserDestroyWindow (WM_DESTROY, WM_NCDESTROY), NtUserSetWindowLong(Ptr), NtUserPostMessage / PeekMessage / GetMessage (a thread's own queue; GetMessage waits), NtUserMessageCall (SendMessage within the thread; DefWindowProc's server part: WM_NCCALCSIZE from the classic frame metrics), NtUserGetThreadState; user32's CallbackWnd shortcut cleared after each callback (IsWindow saw a destroyed window otherwise). NtGdiOpenDCW declined until GDI. user/ntwin.c in rulswtest: class, window, WM_NCCREATE/WM_CREATE with lpParam, IsWindow, text, window and client rectangles (312x174 inside the classic frame), extra bytes, style, procedure, SendMessage, Post/Peek/DispatchMessage, DestroyWindow; gcc and pxx. Left in M4: children's clipping and painting, other threads' windows (cross-thread SendMessage), GDI (DCs, a rasterizer), showing windows, input, the X11 backend.

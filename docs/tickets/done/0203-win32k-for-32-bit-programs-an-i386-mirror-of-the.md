---
id: 0203
type: feature
area: gate
prio: 2
parent: 0200
blocked-by:
owner:
created: 2026-12-24
summary: ReactOS i386 user32/gdi32 in a WoW64 process read win32k's shared area in i386 layouts; NOT keeps x64's
---

# 0203 win32k for 32-bit programs: an i386 mirror of the shared area, 32-bit callbacks, argument structures

Every 32-bit GUI program, and every 32-bit console one too (ws2_32 and gdi32 import user32), runs ReactOS's i386
user32 and gdi32 (0200: ReactOS's own DLLs, Wine's wow64.dll under them). user32 does not only call win32k: it reads
its shared area itself (SERVERINFO, the handle table, the desktop heap's WND, CLS, MENU, ..., CLIENTINFO in the TEB,
gdi32 the GDI handle table and DC_ATTR), and its i386 build reads them in i386 layouts. NOT (nt_w32k.c, nt_win.c,
nt_gdi.c, nt_menu.c: 316 fields, about 600 uses) writes x64's. Windows has no such problem: its 32-bit user32 is
built to read the 64-bit area (KPTR/KHANDLE fields); ReactOS's is not, and we keep ReactOS's DLLs.

State at the start: the 32-bit win32k calls reach NOT (notext table 1 -> NtWow64Call 6 | number << 8,
not/w32ksvc32.lst maps all 741 i386 numbers to x64's by name, scalar arguments widened). The first one,
NtUserProcessConnect, gives the i386 USERCONNECT (0x124 bytes) and is refused. not/w32k_layout32.h
(tools/w32k-layout32.sh, from clang-cl's record layouts of ReactOS's i386 build) has every structure
tools/w32k-layout.sh has, the same names; only TEB's differ, as they should.

Design:

1. A second area, i386: one per NOT, as the x64 one (all WoW64 processes see the same), mapped below 2 GiB in each
   WoW64 process. Its server pointers are a 32-bit base (W32K_SERVER32: above 2 GiB, never a 32-bit program's
   address) plus the same offsets.
2. A mirror, not a second win32k: NOT keeps writing x64's area only. Every i386 structure here is no bigger than
   its x64 one, so each object is mirrored at the same offset, and a server pointer is translated by its base
   alone (SP32(OFF(p))). Arrays with their own stride (the handle table's entries) get their i386 stride at the
   same base offset; strings and window extra bytes are copied as bytes (the extra bytes after the i386 WND).
   Fields are converted by one runtime rule, generated from both headers: size equal -> copied; 8 -> 4: a value
   in the x64 area -> its i386 server pointer, else truncated (handles, a 32-bit program's own pointers, -1).
   When: at the end of each win32k call while a WoW64 process lives, the live objects (by the handle table:
   hundreds) converted again; cheap, and CPU barely matters (owner 12-06). Dirty marks later if it shows.
3. Per-bitness parts kept apart, as Windows: SERVERINFO's apfnClientA/W/Worker are user32's procedures, so the
   i386 SERVERINFO gets the first WoW64 process's (NtUserInitializeClientPfnArrays from a WoW64 process writes
   the i386 one only), and a class's or window's procedure from the other bitness is a server-side thunk to
   CallWindowProc (later: 64<->32 messages between processes are only values, as across processes now).
4. Callbacks (NOT calling user32: window procedures, hooks, loading menus and cursors): the 64-bit ntdll's
   KiUserCallbackDispatcher takes PEB64's KernelCallbackTable. For a WoW64 process notext gives it its own
   table: each entry converts ReactOS's x64 arguments (WINDOWPROC_CALLBACK_ARGUMENTS, HOOKPROC_..., both
   layouts in the two headers) to i386 and calls wow64.dll's Wow64KiUserCallbackDispatcher, which runs the
   32-bit user32's (PEB32 KernelCallbackTable) and converts the result back.
5. Argument structures: the calls with only values work now. Those that pass structures (MSG, CREATESTRUCT,
   LARGE_STRING, WNDCLASSEX, PAINTSTRUCT, RECT is the same, ...) get their i386 reads in NOT's handlers when
   c->wow, one at a time, as programs need them; a table of which calls take which structure, from
   win32k's headers, so a call never silently reads an i386 structure as x64's.

Order: 1+2+3 for SERVERINFO, the handle table, DESKTOPINFO and CLIENTINFO (user32's DllMain, the 32-bit
cmd.exe's first goal), then WND/CLS (a window), 4 (a window procedure), 5 as found; then gdi32's handle table
and DC_ATTR (drawing). The tests: rulswtest's cmd32 step (32-bit cmd.exe /c), then a 32-bit nthello with a
window (MessageBox), on the suite as information until each passes.

Done when: a 32-bit cmd.exe runs /c echo and a 32-bit window program shows a MessageBox and paints, in
rulswtest, both as checks.

## Log

- 2026-12-24: opened.
- 2026-12-24: 12-24 05:40: ReactOS's 32-bit cmd.exe runs /c echo (rulswtest: a check now). The first part of the mirror (SERVERINFO, USER's and GDI's handle tables, DESKTOPINFO, CLIENTTHREADINFO, the TEB32's CLIENTINFO) is enough for user32's and gdi32's DllMains; notext.dll stopped importing ws2_32 (it brought the 64-bit user32 into WoW64 processes). Next: WND/CLS for a 32-bit window, then callbacks
- 2026-12-24: 12-24 05:50: a 32-bit window program runs (user/ntwin32.c, rulswtest checks): class, window, WM_NCCREATE/WM_CREATE with i386 CREATESTRUCTs, a sent message's answer, extra bytes and the title read by user32 from the mirror, DestroyWindow. Steps 1-4 of the design in their first form: WND/CLS mirrored, window procedures in i386 layouts, notext's KernelCallbackTable -> Wow64KiUserCallbackDispatcher, an argument overlay for structures (WNDCLASSEXW, UNICODE/LARGE_STRING, CLSMENUNAME, MSG). Next: a message loop (GetMessage/DispatchMessage), painting (gdi32: DC_ATTR, the GDI handle table in use), MessageBox (dialogs: hooks, LOADMENU callbacks)
- 2026-12-24: 12-24 06:15: ntwin32 also runs a message loop (i386 MSGs through the overlay) and paints: gdi32's attribute file is i386's in a WoW64 process, NOT keeps an x64 copy converted each call (DC_ATTR's FLOATOBJs as ReactOS's i386 EFLOAT_S), TEB32's GDI batch converted to x64 commands; SetTextColor/GetTextColor and FillRect/GetPixel on a memory DC pass. Next: MessageBox (dialogs: hook and LOADMENU callbacks, fonts), a window on screen
- 2026-12-24: 12-24 06:55: a 32-bit MessageBox works: NOT's host-desktop dialog (not-ppm in the test), answered OK, MessageBoxW returns IDOK. More call structures through the overlay (FindWindowEx, GetClassInfo, GetClassName, Begin/EndPaint, CallMsgFilter, TranslateAccelerator, the cursor/icon calls). rulswtest's 32-bit programs get timeout -k (a hung one held the VM). Left: hook and LOADMENU callbacks' arguments, the call-structure table grown as programs need it, a 32-bit window on screen with WM_PAINT
- 2026-12-24: 12-24 07:40: a 32-bit window on screen, painted in WM_PAINT (the host's picture red). Fixed on the way: w32ksvc32.lst held ReactOS's _WIN64 entry and its DBG ones (every i386 call after SetWindowLong one off); the mirror and the GDI attributes' i386 copies now after every 32-bit call and around each callback (user32's UpdateWindow reads hrgnUpdate itself; CreateSolidBrush's brush). Left: hook/LOADMENU callbacks, the mirror's cost (full loops each call), more call structures as programs need them
- 2026-12-24: 12-24 08:10: hook procedures for 32-bit programs (HOOKPROC_CALLBACK_ARGUMENTS and its lParam contents both ways: MSG, CWP(RET)STRUCT, CBT_CREATEWND, CBTACTIVATESTRUCT, MOUSEHOOKSTRUCTEX); ntwin32 checks WH_CBT (a window made smaller) and WH_GETMESSAGE (a changed lParam). Fixed: a 32-bit call answered after a callback (callback_finish) skipped its end (overlay outputs, GDI, mirror). Left: LOADMENU (6) and the other callbacks, the mirror's cost
- 2026-12-24: 12-24 08:50: the 32-bit path's cost: 1000 posted+peeked messages 20.5 s -> 96 ms (~50 us a call; mirror ~14 us, GDI attributes <1 us): shadows of what was converted last (only changes converted again), loops bounded by the entries/slots ever used. SENDASYNCPROC and LOADMENU callbacks converted (all three kinds NOT makes now: 0, 1, 4, 6). Left: more call structures as programs need them; a real 32-bit program (an installer) next
- 2026-12-24: 12-24 09:50: ReactOS's own 32-bit notepad and calc run under NOT, their windows checks in rulswtest (APPSHOTS=1: their pictures in the log). Fixed on the way: class atoms passed through, NtUserBuildHwndList's HWND array (8 bytes each into 4: calc's heap overrun). Next: other handlers that write pointer-sized arrays into a 32-bit program's memory; a 32-bit installer
- 2026-12-24: 10:45 putty32 (PuTTY 0.83 w32, upstream sha256) passes apps-check: its config window. Fixed on the way: APP mode links C:\windows (wow64 looks there for wow64cpu.dll); overlapped pipe I/O of a WoW64 process now completes into the program's IO_STATUS_BLOCK32 (wow64's 64-bit block was gone: 32-bit rpcrt4 saw no lsass answer, 1726, then crashed in advapi32's handler). nthello32 checks 32-bit SEH (passes). Landed 0aa0b81. Next: 7zipinst32 (7-Zip's 32-bit installer, /S).
- 2026-12-24: 11:20 7zipinst32 PASS: 7-Zip 25.01's 32-bit installer runs silently (/S /D=), the installed 32-bit 7z.exe makes and lists an archive; putty32 PASS; suite PASS (ea93). Needed: peload static-pie (a static ELF sat at 0x400000, the installer has no relocations); ReactOS patch 0056 (spec2def: x86 plain stubs out of import libraries; shell32/shlwapi had PathBuildRootW etc. bound to shcore's stubs). Seven's 32-bit tree with 0056: in/ros-2f40c31-sys32-d (use it as ROS_SYSWOW64).
- 2026-12-24: 16:30 nppinst32 PASS: Notepad++ 8.7.5's 32-bit NSIS installer runs silently, the installed 32-bit Notepad++ opens hello.txt (its window). Fixed on the way: GetIconInfo's UNICODE_STRING Buffer back (heap damage), installer closures from 7z, rsaenh in syswow64; 32-bit hardware-fault SEH (notext RtlGetExtendedContextLength/RtlInitializeExtendedContext real, RESET_STATE flag on set-context, ThreadWow64Context; nthello32 'fault seh ok'); window properties mirrored (ntwin32 'props ok'); WM_WINDOWPOSCHANGING/CHANGED WINDOWPOS converted. 32-bit apps passing: putty32, 7zipinst32, nppinst32. Next: other pointer-carrying lParams through NtUserMessageCall (NCCALCSIZE, CREATESTRUCT...).
- 2026-12-24: 20:10 since 16:30: msg_layouts (WINDOWPOS, DRAWITEM, MEASUREITEM, DELETEITEM, COMPAREITEM, COPYDATA) for 32-bit window procedures' callbacks and back, NtUserMessageCall's in only for WINDOWPOS (a same-process window procedure gets the lParam as it is), and a 32-bit sender's to another process marshalled from i386's layout. innoinst32 (Inno Setup 6.4.3, 32-bit Delphi): patch 0057 (manifest <file loadFrom>: comctl32 from system32), then its except blocks: patch 0058 (i386 RtlUnwind keeps EBX/ESI/EDI, an asm wrapper) and i386 frame pointers (tree.patch msvc.cmake /Oy-: RtlpCaptureContext reads [ebp+4]); nthello32 'unwind seh ok' to be needed once the i386 tree with both is the tests' own (rebuild 45a8 running).
- 2026-12-25: 12-25: done. Its checks in rulswtest pass (the 32-bit cmd.exe /c echo; ntwin32: a window, a message loop, painting, a MessageBox), and four upstream 32-bit programs pass apps-check: putty32, 7zipinst32, nppinst32, innoinst32 (Inno Setup 6.4.3, Delphi: installs, its ISCC compiles). Further 32-bit gaps go to 0200 or tickets of their own.
- 2026-12-25: open -> done.

---
id: 0150
type: bug
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-13
summary: Wine 11.0's dwrite.dll, stripped of its debug sections (x86_64-w64-mingw32-strip --strip-debug), no longer loads under NOT (d2d1's delay-load of it finds nothing); the unstripped one does; the sections' layout is the same
---

# 0150 A strip-rewritten dwrite.dll does not load under NOT

What and why.

Done when: 

## Log

- 2026-12-13: opened.
- 2026-12-13: Found 12-13 doing 0145. With wine-build.sh's DLLs stripped (--strip-debug), tools/d3d11-check.sh NOTGPU=1's d2drect crashed at 0 (d2d1.dll+0x1a2dc, its call to DWriteCreateFactory: dwrite.dll not loaded, so the delay-load hook gave nothing). Everything stripped but dwrite: PASS; nothing stripped: PASS. Stripped vs not: the sections' names, sizes, addresses and file offsets the same, only the .debug_* sections gone; the headers differ in Characteristics (+0x200, IMAGE_FILE_DEBUG_STRIPPED), TimeDateStamp, CheckSum, SizeOfImage (0x32b000 -> 0x73000). The other stripped DLLs (d3d11, dxgi, wined3d, d3dcompiler_47, d2d1...) load. Next: load the stripped dwrite.dll with a LoadLibrary probe in the VM and read NOT's log (peload's mapping, its DllMain: init_local_fontfile_loader, __wine_init_unix_call). Until then wine-build.sh copies the DLLs as built.
- 2026-12-14: 12-14, narrowed: the stripped dwrite.dll loads under NOT on its own (a LoadLibrary probe: at its base and relocated) and its DWriteCreateFactory makes a factory both ways. The failure is only in d3d11-check NOTGPU=1 with all of wine-build's DLLs stripped (twice out of twice); all stripped but dwrite passes. d2d1 sits at its preferred base (rdx = its IID_IDWriteFactory, unrelocated); the crash is a jump to 0 straight from its DWriteCreateFactory thunk (the stack's top is d2d1's return address). notext.dll's ResolveDelayLoadedAPI now says on stderr when a delay-load fails (DLL!function, not loaded / no such function, the error): it said nothing in the failing run, so the delay-load either succeeded or was not reached through it. Next: a d2d1-only probe (D2D1CreateFactory, then a WIC bitmap render target: no Direct3D, no not-gpu), and NOT's call log (APPS_TRACE's USR1) around the crash. Parked: the DLLs ship unstripped meanwhile, nothing lost but size.
- 2026-12-16: 12-16, found. Only dwrite stripped is enough (the other DLLs unstripped), 1 run in 4-5, so a race or a layout. d2drect's vectored handler (now kept: each access fault said, module+offset and address): ntdll.dll+0x7d15, ReactOS's loader snapping dwrite's imports (DllBase+FirstThunk of its 2nd descriptor, gdi32; the 1st, advapi32, on the same page, was read). NOT's NtProtectVirtualMemory takes the old protection from /proc/PID/maps (region()); with NOT logging when an address is not there: 'not: 30: /proc/30/maps ends at 32767 bytes, before 0x7f491afed000', 4 protects of dwrite's pages 'not in maps', then the fault. The kernel cuts generated proc files at 32 KiB (ramfs.c GEN_MAX) and regenerates them per read: 0151 (kernel, rainyday). Stripping most likely only decides where dwrite lands (its 0x73000 bytes fit a high gap past maps' end; the unstripped 0x32b000 lands elsewhere; not checked): the bug is any DLL mapped past the 32 KiB. NOT now says so once on stderr (the cut) and, with NOT_MAPS_CHECK=1, each protect not in maps. Blocked on 0151.
- 2026-12-16: open -> blocked.
- 2026-12-16: 12-16, done with 0151 (rainyday's 50f5c32: generated proc files uncut, one text per open file). On a kernel built at 50f5c32: d3d11-check NOTGPU=1 with the stripped dwrite.dll, 10 runs of 10 pass, and maps is never cut. wine-build.sh strips again (--strip-debug: 60 MB to 13; WINE_DEBUGINFO=1 keeps the debug information). On the stripped DLLs: d3d11-check NOTGPU=1, d3d8-ddraw-check and ntd3d9-check PASS. A kernel before 50f5c32 (the NUC's bc07d1b among them) can still fail this way: notgpu-nuc.sh runs want a head image again.
- 2026-12-16: blocked -> done.

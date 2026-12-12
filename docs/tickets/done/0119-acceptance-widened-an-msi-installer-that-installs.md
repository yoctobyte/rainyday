---
id: 0119
type: feature
area: proc
prio: 60
parent: 0083
blocked-by:
owner:
created: 2026-12-12
summary: apps-check gets kinds not covered yet: 7-Zip's MSI through msiexec then its 7z; wine-mono's mcs compiling a WinForms program that runs; a small d3d9 program on softpipe
---

# 0119 Acceptance widened: an MSI installer that installs then runs, a .NET Framework WinForms program, a d3d9 demo

poke's item 2 (12-12, the owner asleep): widen acceptance with app kinds not covered yet. Three: an installer that installs and then runs, a .NET Framework WinForms program (wine-mono, only if it builds within the CPU rules: its released binary is used, nothing built), and a small d3d9 game or demo on softpipe.

Each is a case in tools/apps-check.sh, fetched by tools/apps-fetch.sh (pinned SHA-256, never shipped).

Done when: apps-check passes 7zipmsi, winforms and the d3d9 case; the plain suite still passes.

## Log

- 2026-12-12: opened.
- 2026-12-12: d3d9 demo: user/d3ddemo.c is our own small demo, not a fetched one. No pinned x64 d3d9 demo binary turned up, and writing it keeps it ours. It is a lit, textured cube turning in a PeekMessage game loop, drawn from vertex and index buffers, a texture made in code, a D24S8 depth buffer and fixed-function lighting, plus a red square behind it that the depth test must hide. It reads its own frames back (GetRenderTargetData). tools/d3ddemo-check.sh runs it through ReactOS's d3d9 (wined3d) over Mesa softpipe in a 2 GiB VM. Result: PASS. 379 frames in 60 s (6.3 a second on softpipe, the host loaded); the cube lit in both read-back frames, the square hidden, the background right, the picture moving; 0 calls failed.
- 2026-12-12: MSI: 7-Zip 25.01's x64 MSI (the 7zipmsi case, pinned) is installed by ReactOS's msiexec, /qn with INSTALLDIR, then the installed 7z.exe makes and lists an archive. PASS. Fixed on the way: files NOT creates with a program's name (.exe/.com/.scr), or renames to one, get +x, so a program an installer wrote can be started from Linux too (nt_file.c runnable_name).
- 2026-12-12: .NET (the winforms case): wine-mono 9.4.0's released x86 tarball (it has the 64-bit runtime). The hash is pinned, and the same file from WineHQ and from its GitHub release agrees. Nothing is built. Only bin, etc and lib/mono/{4.0,4.5,gac} go in, 113 MiB, at C:\ReactOS\mono\mono-2.0, where ReactOS's mscoree looks first. In the VM, wine-mono's mcs.exe (itself a .NET program) compiles user/apps/nethello.cs, and the WinForms program runs. It reports a 64-bit .NET 4 runtime, a handle, visible, a button click taken, and 'nethello: ok'. What it took:
- not/pe_il.h: AnyCPU IL-only PE32 images as PE32+, as Windows x64 maps them (peload and image sections). A program starts in mscoree!_CorExeMain through an added import page; a DLL's i386 stub entry is dropped. mono LoadLibrary's the assemblies (mscorlib etc.), and these load converted.
- not/impfix.h + not/drv/notext.c: imports a ReactOS DLL lacks are pointed at its _vista sibling or at notext.dll, NOT's own small DLL of Windows functions ReactOS lacks: GetCurrentProcessorNumberEx, CancelIoEx, K32* (psapi), TryAcquireSRWLockExclusive, inet_pton... notext can also override a function ReactOS gets wrong for NOT (ovr_kernel32_HeapCreate). No ReactOS file is patched. With the patched kernel32 (APPWINRT), libmono needs only 2 imports moved; with the ISO's kernel32, 26.
- HeapCreate(HEAP_CREATE_ENABLE_EXECUTE): ReactOS's kernel32 drops the flag and its heap commits read-write. Linux then faults mono's delegate thunks there (the first window message: a NullReferenceException in NativeWindow's WindowClass.Callback). notext's override makes such a heap: reserved and committed executable through a commit routine, 64 MiB, not growable.
- Static TLS: ReactOS's loader gives TLS only to DLLs loaded at the start. libmono has .tls, and mscoree LoadLibrary's it, so the .NET program's start page also imports libmono by its path (when installed) and it loads with the program.
- NtUserWaitMessage (WinForms' loop spun on it, the log flooding the console).
- NtGdiGetNearestColor.
- An intermittent 'Could not load Mono': img_fill wrote the IL start page at an uninitialized offset for any image impfix changed. Fixed.
- tools: apps-check per-case VM memory, APPREG and APPEXTRA (more VM time for mcs), tars as ustar (busybox reads long paths), APPS_TRACE=2. NOT_TRACE=prefixes (and wndproc, exception with the fault's Linux mapping, vm): a light call log that a slow console does not cut.
Open: the form's client area is not painted. The frame and caption are drawn, and the button's focus rectangle (XOR); the red background, the label and the button face are not. gdiplus (Wine's) draws into DIBs and StretchDIBits/AlphaBlend's them to the window (38 StretchDIBits seen). NtGdiGetGlyphOutline is still missing (gdiplus' text). So the winforms case still fails its picture check (red); its functional checks pass.
- 2026-12-12: WinForms painted. The black client area came from NtGdiGetNearestColor missing: WinForms fills its background through it, and the failed call read as black. Now it returns the colour itself (NOT's DCs are true colour). Text: Mono's WinForms draws strings through gdiplus, which rasterizes in software with GetGlyphOutline. Added NtGdiGetGlyphOutline: GGO_METRICS, GGO_BITMAP and GGO_GRAY2/4/8_BITMAP from NOT's own glyphs (stb_truetype), with GGO_GLYPH_INDEX. Outlines (GGO_NATIVE/BEZIER) are not done yet (GDI_ERROR), and the matrix is not applied. The winforms case now PASSES: a red form with its label 'WinForms on NOT' and its button 'Click' drawn, and the functional checks. Done-when met: an MSI installer installs and its program runs (7zipmsi), a .NET WinForms app runs (winforms), a d3d9 demo runs on softpipe (d3ddemo-check.sh).
- 2026-12-12: open -> done. an MSI installer, a .NET WinForms app and a d3d9 demo all pass

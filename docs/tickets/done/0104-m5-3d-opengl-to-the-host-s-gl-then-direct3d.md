---
id: 0104
type: feature
area: proc
prio: 35
parent:
blocked-by:
owner:
created: 2026-12-10
summary: opengl32 to the host's GL (an EGL/GLX context in the display helper, its surface the window's), then Wine's wined3d for d3d8/9/11 and dxgi; dxdiag runs today without 3D
---

# 0104 M5: 3D: OpenGL to the host's GL, then Direct3D (wined3d)

Part of 0083's M5 (Wine's higher DLLs, everyday apps). From the M5 survey of
2026-12-10 (13 ReactOS programs in rulswtest's APP mode; see 0083's log).

No 3D: opengl32 has no ICD. A GL context from the host (EGL or GLX, in the display helper, rendering into the window's surface), then Wine's wined3d for Direct3D 8/9/11 and dxgi.

Done when: a GL test program draws a triangle seen in the window's picture; then a d3d9 one.

## Log

- 2026-12-10: opened.
- 2026-12-11: **OpenGL: done, in software.**
  - ReactOS's opengl32 has its own software GL 1.1 (Mesa 2.6, through SetDIBitsToDevice); it needs no ICD.
    It worked once NOT answered NtGdiGetDCDword (GetObjectType's memory-DC question) and NtGdiExtEscape
    (opengl32 asking the display driver for an ICD: none, 0).
  - user/ntgl.c is in rulswtest: a red triangle on blue, read back from the back buffer and, after
    SwapBuffers, from the window.
- 2026-12-11: **Direct3D 9: not yet.**
  - user/ntd3d9.c (not in the suite yet): Direct3DCreate9 fails. wined3d (d3dwine.dll) skips every
    PFD_GENERIC_FORMAT pixel format by design (GDI software GL 1.1), so it finds none ("No suitable pixel
    formats found"). GL 1.1 would be far too little for it anyway.
  - It needs a modern GL behind opengl32: the host's (this ticket's first idea) or, where there is no GPU
    (the test VM), a modern software one: Mesa's softpipe or llvmpipe, built for Windows.
- 2026-12-11: **done: Direct3D 9 over Mesa's GL.**
  - **The GL: tools/mesa-build.sh.** Mesa 24.2.8's opengl32 for Windows (gallium softpipe, GL 3.3, no LLVM),
    built from the release tarball (MIT, SHA-256 pinned) with mingw: nice'd, 2 jobs, memory-capped,
    cached.
    - Windows 7's API, so no WaitOnAddress.
    - ReactOS's msvcrt has no qsort_s, so Mesa's calls are renamed to our own heap sort (and its __imp_
      pointer, as stdlib.h declares it dllimport).
    - Two DLLs: opengl32.dll in ReactOS's one's place, and libgallium_wgl.dll.
  - **NOT fixes:**
    - A new thread starts 40 bytes below its stack's top (the kernel's home space, as Windows' and
      ReactOS's KiInitializeContextThread). An exception's unwind used to read past the stack's top, and
      the second fault killed the process (wined3d's command-stream thread).
    - WM_NCCALCSIZE's answer is kept inside the window and never inverted (wined3d's 10x10 window).
    - NtGdiGetDeviceGammaRamp (the identity) and NtGdiSetDeviceGammaRamp (the identity only: NOT's
      displays apply no gamma).
    - Crash reports now give rcx, rdx, r8, r9, rsp and an access violation's address. A failed exception
      dispatch says where the thread was, its stack's bounds and the fault.
  - **Check: tools/ntd3d9-check.sh** (APP mode, VM with 2 GiB). user/ntd3d9.c draws a red triangle on blue
    through d3d9 → wined3d → Mesa → GDI; it is read back from the window and seen in its picture. wined3d
    calls the adapter "NVIDIA GeForce 8800 GTX" (its default for a GL it does not know).
  - **Memory:** at the suite's 512 MiB, wined3d plus softpipe died in RtlAllocateHeap's memset. The fault
    was on memory NOT had committed (MAP_NORESERVE), probably the VM out of memory (not proven); Windows
    would fail the commit instead. At 2 GiB it runs.
  - **Bundle:** tools/not-bundle.sh ships Mesa's opengl32 and libgallium_wgl with d3d9 and d3dwine when
    MESA_OUT has them.
  - **Not done:**
    - The host's GPU (a GL ICD carrying calls to the host): later, with the GPU drivers.
    - llvmpipe: needs LLVM built for mingw; asked first, per poke.
    - d3d8, ddraw, d3d10/11 and dxgi: untried (wined3d has them).
    - The VM's memory question above.

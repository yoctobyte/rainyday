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

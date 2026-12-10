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

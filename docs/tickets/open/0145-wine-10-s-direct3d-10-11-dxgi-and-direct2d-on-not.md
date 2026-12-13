---
id: 0145
type: feature
area: proc
prio: 55
parent: 0083
blocked-by:
owner:
created: 2026-12-13
summary: Wine 10's Direct3D stack (wined3d, d3d8-11, dxgi, d3dcompiler_47, d2d1) on NOT: measured to fit ReactOS's DLLs but for 12 small exports; replaces ReactOS's older d3dwine and adds D3D10/11 and Direct2D.
---

# 0145 Wine 10's Direct3D 10/11, DXGI and Direct2D on NOT (wined3d)

What and why.

Done when: 

## Log

- 2026-12-13: opened.
- 2026-12-13: Measured 2026-12-13 against the Wine 10.0 PE builds on plexus (/usr/lib/x86_64-linux-gnu/wine/x86_64-windows) and ReactOS's DLLs (the ISO's system32, ros-patched, their _vista siblings, notext.dll): wined3d, d3d8, d3d9, ddraw, d3d10, d3d10_1, d3d10core, d3d11, dxgi, d3dcompiler_39/47, d2d1, dcomp, dxcore, rtworkq, mfplat, mf, mfreadwrite, xaudio2_9, xinput1_4 import only ordinary Windows DLLs (no win32u, no Wine-only ntdll calls, no Unix-side .so). What ReactOS lacks: wined3d 10 (9 gdi32 D3DKMT* calls: adapters, devices, video memory; stubs make wined3d fall back to its defaults; and kernel32 SetThreadDescription), ResolveDelayLoadedAPI (kernel32: the delay-load helper of d2d1 and the mf* DLLs), SetThreadDescription (xinput1_4), kernelbase.dll for mfplat/mfreadwrite. All fit in notext.dll. Not usable as they are: dwrite (FreeType in a Unix .so), winegstreamer (GStreamer, Unix), winevulkan (Unix); d3d12 needs vkd3d over Vulkan. ReactOS's own d3d8/d3d9/ddraw are on its older wined3d (d3dwine.dll); Wine 10's replace them. Plan: the 12 exports in notext.dll; Wine 10's DLLs into the image (built from Wine's source with mingw, as the distro compiles on install; the host's binaries for the first trial); a D3D11 test (a triangle through d3d11/dxgi, read back like d3ddemo's) on llvmpipe, then the real GPU (0120).
- 2026-12-13: Owner 2026-12-13: base on Wine 11.0 (the stable line, its 11.0.x point releases); pinned as WINE_TAG in not/upstream.conf (0146). Measured against the host's Wine 10 PE DLLs; recheck against 11.0. Order: after the single ReactOS commit.

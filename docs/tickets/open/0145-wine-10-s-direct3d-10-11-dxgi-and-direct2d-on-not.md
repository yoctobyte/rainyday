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
- 2026-12-13: Trial with the host's Wine 10.0 PE DLLs (d3d11, dxgi, wined3d, d3dcompiler_47 beside the program): Direct3D 11 runs on NOT. notext.dll got 11 exports (SetThreadDescription; ResolveDelayLoadedAPI; gdi32's D3DKMT*: wined3d gives up on the adapter and each display without OpenAdapterFromLuid, OpenAdapterFromGdiDisplayName and CreateDevice, so they describe one adapter with fixed handles; video memory and DCs over texture memory say not supported, where wined3d has fallbacks). New user/d3d11tri.c + tools/d3d11-check.sh: a red triangle over a blue clear, shaders by d3dcompiler_47, read back from the back buffer. NOTGPU=1 (not-gpu with the overlay's llvmpipe, as 0120's e2e): feature level 11_0, middle ff0000 corner 0000ff, PASS. Default (softpipe in the program): softpipe lacks ARB/EXT_polygon_offset_clamp, so wined3d stops at 9_3, where Wine's d3d11 runs only a shader's Direct3D 9 part (AON9), which Wine's d3dcompiler_47 does not write: a gap in Wine, not filled; that mode checks the device only (PASS). Debug channels: Wine's PE DLLs read WINEDEBUG as they load, and NOT does not pass the VM shell's environment, so d3d11tri.exe FRAMES CHANNELS reruns itself as a child with it set (tools/d3d11-check.sh WINEDEBUG=...). rulswtest PASS with the new notext.dll. Next: Wine 11.0's own DLLs (built from the tag in not/upstream.conf), then d2d1 and d3d10, then into the image.
- 2026-12-13: Wine 11.0 from its release tarball (SHA-256 and Alexandre Julliard's signature checked; pinned in not/upstream.conf): new tools/wine-build.sh (the PE half only, configured without the Unix side's libraries; d3d11, dxgi, wined3d, d3dcompiler_47; 5 minutes at -j2). Its imports against ReactOS: one export more than 10.0's, gdi32's D3DKMTEscape (Wine's private present-rectangle escape; its answer unused): in notext.dll, not supported. tools/d3d11-check.sh now takes wine-build's DLLs: NOTGPU=1 PASS (11_0, middle ff0000 corner 0000ff). upstream-check checks the Wine tarball too.
- 2026-12-13: Direct2D: Wine 11.0's d2d1 draws on a D3D11 swap chain's surface (user/d2drect.c, in tools/d3d11-check.sh's NOTGPU=1 run: a red rectangle over blue, read back right; PASS with the triangle). d2d1 makes a DirectWrite factory for every render target, so it needs dwrite.dll: Wine's PE half, unchanged, built too; without its Unix side (FreeType) it loads and makes factories, and text, its font part, is not there (Wine's, not filled). Its 4 exports ReactOS lacks in notext.dll: RtlFindExportedRoutineByName (an export-table lookup: Wine's startup asks ntdll for its Unix-call entry with it, does not find it, goes on) and gdi32's GetFontRealizationInfo/GetFontFileInfo/GetFontFileData (failing: no DirectWrite fonts from GDI ones). wine-build.sh now builds d3d10, d3d10_1, d3d10core, d3dcompiler_39, d2d1 and dwrite too (imports all covered). rulswtest PASS.

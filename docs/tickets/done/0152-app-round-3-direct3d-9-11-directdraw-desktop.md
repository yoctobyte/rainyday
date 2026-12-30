---
id: 0152
type: umbrella
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-16
summary: App round 3 (poke 12-16): Direct3D 9, Direct3D 11 and DirectDraw programs, and desktop ones: DOSBox-X (DirectDraw, Direct3D 9), WinMerge (Win32/GDI); mpv and KeePassXC tried and set aside (Windows 10 DLLs ReactOS has not got)
---

# 0152 App round 3: Direct3D 9/11, DirectDraw, desktop programs

What and why.

Done when: 

## Log

- 2026-12-16: opened.
- 2026-12-16: 12-16, picked (the owner named none; poke: D3D9, D3D11, DirectDraw, freely licensed or freeware without an account, one or two desktop programs). Fetched from GitHub releases, each SHA-256 as GitHub's digest: mpv (shinchiro 20261210), DOSBox-X 2026.12.01 (vsbuild win64: its SDL 1 build, which has SDL's DirectDraw driver and its own Direct3D 9 output), WinMerge 2.16.60.2, KeePassXC 2.8.0. Test files: user/apps/redblue.mkv (2 s, FFV1, red|blue), redblue.com (34 bytes: mode 13h, half red half blue), hello2.txt. Missing calls added to notext.dll (20; UPSTREAM.md) and NOT's vulkan-1.dll (not/drv/notvk.c: Vulkan's loader with no driver). Set aside, recorded here and not fixed: KeePassXC (Qt 6: Qt6Core imports icuuc.dll, Windows 10's ICU; Qt6Gui imports d3d12.dll, which the owner ruled out) and this mpv (dwmapi, shcore, avrt, bcryptprimitives, and the core-winrt/core-path/synch-l1-2 API sets, which forward to combase and kernelbase: ReactOS has none of them; whole Wine DLLs for these would be the next layer, larger than round 3). mpv's d3d11 output would want FL 10+ in the VM anyway (not-gpu). Left: DOSBox-X (DirectDraw: hangs after wined3d's start, being traced; then Direct3D 9) and WinMerge (its window titled 'WinMerge': runs).
- 2026-12-16: 12-16, the round in the default set: apps-check dosboxx PASS (DOSBox-X on GDI: redblue.com's red and blue in a window titled by the program) and winmerge PASS (hello.txt and hello2.txt compared, the changed line's yellow in its window); rulswtest and d3d11-check NOTGPU=1 PASS with notext's additions and vulkan-1.dll. Open from it: 0153 (DOSBox-X's DirectDraw and Direct3D 9 paths stall: apps-check dosboxx-ddraw / dosboxx-d3d9, not in the default set), 0154 (WinMerge's menu labels garbled). Not reached this round: a Direct3D 11 program (mpv set aside: Windows 10 DLLs); DirectDraw and Direct3D 8/9 are covered by ntddraw, ntd3d8, ntd3d9 and d3ddemo meanwhile.
- 2026-12-17: 12-17: Direct3D 11 and 9 through a real library. SDL 2.32.10's own SDL2.dll (libsdl-org's mingw build, zlib, unchanged; sha256 as GitHub's digest) under user/sdlrender.c (SDL's renderer forced to one backend: blue clear, red rectangle, read back with SDL_RenderReadPixels). tools/sdlrender-check.sh: direct3d (Wine's d3d9) fully right on softpipe, 67 frames. direct3d11 (Wine's d3d11 plus dxgi, SDL's fxc-compiled shaders): through not-gpu (NOTGPU=1, wined3d at 11_0) fully right, red middle and blue corner; on softpipe (9_3) the device and its clear only, the draw comes out empty, as d3d11tri's. NtUserClipCursor and NtUserGetClipCursor (SDL calls them each frame) now keep the rectangle (not confining the host's pointer); user/ntclip.c in the suite. Left: DOSBox-X's DirectDraw and D3D9 (0153).
- 2026-12-17: 12-17, closed: round 3 covered. Direct3D 9 (SDL's direct3d; DOSBox-X's GDI path in the default set), Direct3D 11 (SDL's direct3d11 through not-gpu), DirectDraw and Direct3D 8 (our own ntddraw and ntd3d8), desktop: WinMerge and DOSBox-X in apps-check. Elsewhere: DOSBox-X's own DirectDraw and D3D9 outputs (0153), WinMerge's toolbar labels (0154); mpv and KeePassXC need Windows 10 DLLs ReactOS has not got.
- 2026-12-17: open -> done.

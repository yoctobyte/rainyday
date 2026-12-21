---
id: 0153
type: bug
area: proc
prio: 40
parent: 0152
blocked-by:
owner:
created: 2026-12-16
summary: DOSBox-X's DirectDraw (SDL 1 directx driver) and Direct3D 9 (output=direct3d) paths under NOT: DirectDraw hangs in its set-up (window hidden, never shown; main thread in a Sleep loop), Direct3D 9's window stays black and the DOS side never runs its first command; GDI (windib, surface) works
---

# 0153 DOSBox-X's DirectDraw and Direct3D 9 outputs stall

What and why.

Done when: 

## Log

- 2026-12-16: opened.
- 2026-12-16: 12-16, found in round 3 (0152). DirectDraw (dosboxx-ddraw): DOSBox-X's log stops after wined3d's start; NOT's call log: the SDL window shown SW_HIDE and never shown again, the main thread's last calls the video set-up (SetWindowLong, SetMenu, EnumDisplaySettings, GetDeviceGammaRamp, SetEvent), then 9000+ NtDelayExecution; thread 688's last call an allocation, no syscall after (busy in user space: softpipe, or a spin). Direct3D 9 (dosboxx-d3d9): a window, black, its title stays 'DOSBOX-X' (the DOS side never reaches its first -c command). The same program on GDI (windib, surface output) runs everything and shows the picture: apps-check dosboxx PASS. Next: which thread spins (a sampling of its RIP), and whether the d3d9 path waits on wined3d's presentation.
- 2026-12-16: 12-16: the D3D9 stall was two things. (1) Kernel, fixed by rainyday in b6c7d3d: gen_pid_maps rescanned the unsorted vma list per line, O(n^2) under the BKL. With DOSBox-X at 14000+ regions one read took tens of seconds, and NOT reads maps on each protect and query, so the VM froze about 150 s in. Found with VMMON (new: a qemu monitor socket): CPU1 in gen_pid_maps, CPU0 at bkl_lock. On b6c7d3d it no longer freezes: the program runs until the 120 s kill. (2) Left: the region count still climbs about 300/s (28000 by the end, limit 65530). Mesa's softpipe (libgallium_wgl sp_create_tex_tile_cache) callocs about 260 KiB tile caches over and over; ReactOS's heap commits each at a fresh, higher address and decommits the freed ones (4 KiB kept, 252 KiB hole), never reusing them. NOT's decommit is exact. user/ntheapgrow.c (two live 260 KiB blocks, the older freed each round) reuses fine, so the failing pattern is Mesa's interleaving, not plain alloc/free. The window stays black (grey bar), title DOSBOX-X - 3000 cycles_ms, so DOS runs but the screen isn't drawn. Next, if picked up: reproduce the tile-cache pattern in ntheapgrow (calloc plus small allocations between), then decide whether ReactOS's heap (layer 4) or the softpipe stand-in is the place. On real hardware virgl replaces softpipe. New tools: APPS_SECS, APPS_MEM_WATCH (free memory and region count, one maps dump), NOT_TRACE=vmstack (each allocation's callers on the stack).
- 2026-12-22: fixed, both paths. The DirectDraw hang was the same growth as D3D9's: Mesa's softpipe 260 KiB tile caches in one ReactOS heap, 10000 regions a minute, the window never shown. NOT_TRACE=vmstack (now also each decommit's callers) showed 2297 fresh 260 KiB commits at back-to-back addresses before any decommit: freed blocks of that size were not reused, the segment kept committing above them, and once decommitted (a page kept at each end) the 252 KiB holes never fit either. ReactOS patch 0038: a heap made without a VirtualMemoryThreshold takes 128 KiB less a page (glibc's mmap threshold), so such blocks are their own allocations, released whole. 0037 (decommit only past both thresholds, the PEB's free total 16 MiB) kept as the documented behaviour; alone it did not help. On ad82dd9: dosboxx-d3d9 PASS, regions steady at 1139 (were 36000+ in 2 min); dosboxx-ddraw PASS (window shown, 330 regions); all apps, sdlrender, suite PASS. Also apps-check APPS_MAPS_AT=N (one maps dump N s in), tools/vm-rip-sample.py (RIPs from VMMON's monitor).

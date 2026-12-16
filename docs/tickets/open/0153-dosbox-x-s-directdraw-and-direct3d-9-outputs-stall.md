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

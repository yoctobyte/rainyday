---
id: 0162
type: bug
area: proc
prio: 30
parent: 0161
blocked-by:
owner:
created: 2026-12-17
summary: w64devkit's sh.exe (unabashed, skeeto's native bash 5.3 for Windows: fibers, job objects, I/O completion ports, guard pages) crashes on NOT at start: an arena whose begin is near 0 (sh.exe+0x13de5 writing 0x10) right after a reserve, a commit and a PAGE_GUARD protect, none of them failing
---

# 0162 w64devkit's sh.exe (unabashed) crashes at start

What and why: w64devkit's own shell, unabashed (skeeto's bash fork), crashes at start on NOT, so make in round 4 (0161) runs its recipes through cmd.exe instead. A shell is the first thing a toolchain user reaches for.

Done when: apps-check w64devkit-sh passes (`sh-unabashed.exe -c 'echo sh says hi'`).

## Log

- 2026-12-17: opened.
- 2026-12-17: found: not NOT. sh.exe creates a fiber and switches to it. ReactOS's amd64/fiber.S has BaseFiberStartup and SwitchToFiber as UNIMPLEMENTED stubs that just return ("Unimplemented BaseFiberStartup" in the trace), so no 64-bit fiber ever ran. sh then used an arena the fiber should have set up: begin 0, the fault at sh+0x13de5 writing 0x10.
  - ReactOS patch 0036 implements both. BaseFiberStartup passes the context's Rcx and Rdx to BaseThreadStartup. SwitchToFiber is in C on amd64 and moves the TEB fields as i386 does; its register switch comes from Wine 11's x86_64 switch_fiber.
  - The trim keeps sh.exe as bin/sh-unabashed.exe, so make doesn't pick it up. New case apps-check w64devkit-sh, outside the default set.
- 2026-12-18: PASS with patch 0036 (khead7 ad82dd9): sh-unabashed.exe -c 'echo sh says hi' prints it, status 0. In one batch with it: all 16 apps, sdlrender-check and the main suite PASS. w64devkit-sh is in apps-check's default set now; /scratch/rainyday/ros-patched has 0036.
- 2026-12-18: open -> done. 64-bit fibers work: patch 0036

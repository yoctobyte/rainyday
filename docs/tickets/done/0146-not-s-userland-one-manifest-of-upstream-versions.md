---
id: 0146
type: chore
area: build
prio: 70
parent: 0083
blocked-by:
owner:
created: 2026-12-13
summary: Owner 2026-12-13: one manifest of everything NOT's userland is built and tested against (upstream versions, hashes, toolchain), and a clear plan for whatever is patched or put on top. Done when not/upstream.conf pins every source, the scripts read it, not/UPSTREAM.md lists every layer and patch with its purpose, and tools/upstream-check.sh checks what is on disk against it.
---

# 0146 NOT's userland: one manifest of upstream versions, and the patch plan

What and why.

Done when: 

## Log

- 2026-12-13: opened.
- 2026-12-13: Done: not/upstream.conf pins every source NOT's userland is built and tested against (the ReactOS live CD and its archive by SHA-256, the system32's own commit 56ca095, ros-build's core and shell commits, Wine's tag for 0145, wine-mono, Mesa, Alpine and virglrenderer for not-gpu's overlay, OpenDyslexic, clang 21 and mingw gcc 13); tools/ros-build.sh and tools/mesa-build.sh read their pins from it; not/UPSTREAM.md lists the six layers, where a change goes (NOT, notext.dll, a ReactOS patch, the compatibility patch, a whole DLL, or not at all), each of the 32 ReactOS patches by purpose (what only NOT gives, newer exports, ReactOS bugs), tree.patch's parts and notext.dll's exports; tools/upstream-check.sh checks the disk and the tree against both (PASS; removing a patch makes it fail). Seen on the way: the live CD's file name says g0db2415 but its ntoskrnl is 56ca095.
- 2026-12-13: open -> done.

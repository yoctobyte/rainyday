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

What and why.

Done when: 

## Log

- 2026-12-17: opened.

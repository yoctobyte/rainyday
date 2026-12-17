---
id: 0155
type: feature
area: proc
prio: 50
parent: 0083
blocked-by:
owner:
created: 2026-12-17
summary: NOT throughput pass (poke 12-17): user/ntbench.c and NOT_PROF=1 measure the common paths (an NT call, GDI text and blits, messages, window creation); fix the worst in NOT, hand the kernel's share to rainyday
---

# 0155 NOT throughput pass

What and why.

Done when: 

## Log

- 2026-12-17: opened.
- 2026-12-17: 12-17, first pass, on b6c7d3d, in rulswtest's APP mode (1 s per test, microseconds per operation, first run then after): null NT call (QueryPerformanceCounter) 79.6 -> 26.4; TextOut 32 chars into a memory DC 255 -> 31.6; DrawText 1765 -> 233; BitBlt 200x150 between memory DCs 20444 -> 74; TextOut into a window DC with GetDC/ReleaseDC 533 -> 299; SendMessage to its own window 2.8 -> 2.1 (user32's own); SendMessage to another thread 657 -> 305; PostMessage plus PeekMessage 277 -> 61; CreateWindowEx plus DestroyWindow of a child 9165 -> 2422. plexus is shared, so single runs vary; the direction holds everywhere. Fixes: (1) blit_in: a same-size SRCCOPY from a colour surface copies whole rows (it did a 64-bit division, img_px and rop3 per pixel). (2) arg(): the stack's arguments 4..15 read in one process_vm_readv per call and kept (each arg(c, i >= 4) was its own read, again on every ask). kprof: NOT made about 7 process_vm_readv per NT call, 1.3 us each. (3) The handler found by name once per call number, then kept (it was strcmp down 417 entries on every call: 1-5 us, up to 100). New: user/ntbench.c; NOT_PROF=1 (each call's time in NOT by number: lookup, handler, display flush; replies apart), dumped and reset by the program with OutputDebugString("not-prof-dump" / "not-prof-reset"). Checked: rulswtest PASS, d3d8-ddraw-check, sdlrender-check, apps-check winmerge and dosboxx PASS. Left: NT call fixed cost (now about 15 us in NOT: still about 6 peeks per call, poll, read, write; the rest of the round trip is the kernel's forwarding and scheduling: rainyday, with kprof numbers); cross-thread SendMessage (NtUserMessageCall about 200 us, NtCallbackReturn about 100); ReleaseDC's display flush (about 190 us, the ppm backend's); DrawText's GDI calls (about 15-20 us each).
- 2026-12-17: 12-17, second pass. plexus at load 14-23 made wall-clock runs swing up to sixfold, so measured in system calls per request instead (kprof, rainyday's e40f961, same ntbench, NOT 0ca3040 against this): process_vm_readv per request 4.56 -> 0.79, all of NOT's system calls 9.5 -> 6.0, their kernel time 26.6 -> 16.1 us. Fixes: (1) ntdll_sym's export lookups kept per process and ntdll base (each cross-thread SendMessage, exception and APC walked ntdll's export table: about 150 reads; gprof showed 3.2M peeks from it in 5 s of xsend). (2) The paint table's scans stop past the last slot in use (paint_window ran over all 1024 on each GetMessage/PeekMessage). (3) The open-call list hashed by tag (live_add/live_del were linear over 2048). (4) Requests read 16 at a time: with 0156 one read gives every queued one; an older kernel gives one, as before. ntbench takes a test name (ntbench.exe 5 xsend); NOT built with -pg writes gmon.out at not-prof-dump. Checked on e40f961: rulswtest, d3d8-ddraw-check, sdlrender-check, apps-check winmerge and dosboxx PASS.

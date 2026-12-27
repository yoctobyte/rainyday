---
id: 0225
type: feature
area: proc
prio: 50
parent: 0200
blocked-by:
owner:
created: 2026-12-27
summary: 32-bit console programs on a terminal: NOT's consoles for WoW64 (their requests' i386 layouts converted), Far Manager as the full-screen test
---

# 0225 Consoles for 32-bit programs

What and why.

Done when: 

## Log

- 2026-12-27: opened.
- 2026-12-27: Found with Far Manager (apps-check far32): a 32-bit console program got no console on a terminal (nt_csr.c sent WoW64 programs' CONSRV calls past nt_con.c: its requests are x64's layouts). Now: not/con32.h, made by tools/con32-gen.sh from ReactOS's conmsg.h with both mingw compilers (offsetof of every field, both ABIs), drives a field-by-field conversion in nt_con.c (in on the call, back on the reply; buffers in the message mapped through it). A 32-bit program's Ctrl+C is still the default (SIGINT): kernel32's i386 control routine needs a 32-bit thread (thread_inject is 64-bit only). Test: the suite runs ntcon 32-bit under ptyrun (up to its line read); apps-check far/far32 render Far's terminal (tools/vt-render.py). Fixed on the way: the no-console GetSelectionInfo was answered at 596 (GetProcessList's number).
- 2026-12-27: Then: a 32-bit program connects to CONSRV twice (its 64-bit side's kernel32, then its i386 one): two consoles on one terminal, the keys in the first, its reads waiting in the second; a process connecting again now gets the console it has (the later control routine and wait event kept). Ctrl+C: thread_inject starts kernel32's i386 control routine on a WoW64 thread (its i386 CONTEXT and stack; its TEB32's ids filled: the handler saw the main thread's id). Far Manager (far, far32) ended its window thread with PostMessage(WM_QUIT), which NOT's GetMessage returned as an ordinary message (FALSE only for PostQuitMessage's): fixed, ntpaint checks it. Results: far and far32 PASS (the viewer drawn, F10, status 0: job 20261227-105108-cde4); default suite PASS (-105106-2f04); WOW32 suite on wow32-ae with the 32-bit ntcon through Ctrl+C, Ctrl+Break, process groups.
- 2026-12-27: WOW32 suite PASS on wow32-ae, the 32-bit ntcon through its end (status 58, CONTROL_C_EXIT: job 20261227-110318-2363); pushed 908c73a9.
- 2026-12-27: open -> done. 32-bit console programs on a terminal: output, input, line mode, Ctrl+C/Break, process groups; Far Manager both bitnesses

---
id: 0127
type: bug
area: proc
prio: 45
parent: 0083
blocked-by:
owner:
created: 2026-12-12
summary: rulswtest's ntcon hangs in a console call after its tall-buffer step when the suite's timing shifts; NOT never answers it
---

# 0127 NOT's console: a request never answered (ntcon stuck before "ready for keys"; timing-dependent)

What and why.

Done when: 

Seen 12-12 while doing 0124. With ole32, combase, coml2 and oleaut32 added to rulswtest's base staging (1.7 MB
more in the initramfs; no program of the suite before ntcon loads them), ntcon failed in 2 of 2 runs, identically:
its output stops after "a buffer taller than the window right"; "ready for keys" is never drawn, so ptyrun sends no
keys; and its next "say" (after a WaitForSingleObject on the input with a 10 s limit) never comes. The process
is killed by the 60 s timeout. So one of SetConsoleScreenBufferSize (80x25 again), SetConsoleMode,
SetConsoleCursorPosition or WriteConsoleW was never answered: nt_con.c renders after every request it answers,
so the text would have been drawn. NOT's log shows nothing for it. Without those DLLs (2 runs, host load 20-32)
it passes; with NOT_TRACE of the request calls it passed too (the timing again). So: a request lost or left
pending in NOT's console path (nt_con.c's pend/answer, or the port it comes by), shown by timing.

To reproduce: put "ole32.dll combase.dll coml2.dll oleaut32.dll" back into rulswtest.sh's ros_files (beside
dsound.dll), run the plain suite. Next step: on ptyrun's timeout, dump NOT's pending console requests (a
SIGUSR2 dump in nt_con.c), or flip verbose by SIGUSR1 just before ntcon's tall-buffer step.

## Log

- 2026-12-12: opened.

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
- 2026-12-12: found and fixed. The guess above was wrong: no request went unanswered. NOT's SIGUSR2 dump (new: not.c
  keeps every call not answered yet; nt_con.c's con_dump the consoles) showed, in both stalled runs of 15 under
  tools/ntcon-stress.sh (new: ntcon 15 times in one VM, COM DLLs staged), ntcon's ReadConsoleInput held with no
  input: it had written "ready for keys" and was waiting for keys, but ptyrun never saw the text. nt_con.c's
  out_flush waited at most 1 s for a terminal that took nothing (its fd non-blocking) and then dropped the rest:
  the tall-buffer step's big redraw filled the pty while ptyrun was slow (a busy VM), and the next output was lost.
  Now output a terminal does not take is kept in a backlog (in order, grown as needed up to 8 MB, then dropped and
  said) and sent from the poll loop on POLLOUT; NOT never waits on a terminal, except 2 s at a console's end.
  The same drop explains the earlier ntcon stalls under host load. Checked: ntcon-stress 15 of 15 (was 13 of 15);
  the COM DLLs are back in rulswtest's base set and ntwasapi (0124) runs in the suite.
- 2026-12-12: open -> done. Fixed: console output a slow terminal did not take is kept and sent on POLLOUT, never dropped. ntcon-stress 15/15, plain suite PASS with COM staged and ntwasapi in it.
- 2026-12-12: reopened. One stall again in the suite after the fix (1 of 6 suite runs; ntcon-stress 30/30): the
  same signature, ntcon in ReadConsoleInput (api 513 held), nothing unsent (staged or backlog), and "ready for
  keys" not in ptyrun's log by its 45 s end. So the text was never rendered or never written; the backlog fix
  removed one cause, not all. The dump now also shows the shown buffer (size, window, cursor, dirty count and its
  rows) to tell those apart next time. Note too: ptyrun's wait limit counts from the script's start, not the step's.
- 2026-12-12: done -> open. reopened: a stall of the same signature once more in the suite
- 2026-12-12: suite stall again (12-12, 0133's run): cause found, in the kernel: a pty slave's write drops what the master's 4 KB ring has no room for and returns n (kernel/tty.c pty_slave_out), so NOT never sees EAGAIN and its backlog never works. con.raw ends mid-row-20 of the tall-buffer redraw (~8 KB); NOT's dump: nothing unsent, "ready for keys" drawn. Kernel ticket 0136; 0127 blocked by it.
- 2026-12-12: open -> blocked. on 0136 (the kernel's pty drops output)
- 2026-12-12: kernel 0136 landed (654ad03: a pty slave's writer waits for room in the master's ring). With a kernel
  built at 522cdd3: ntcon-stress 0 of 30 stalled. The stall's cause, NOT's output dropped by the pty although
  NOT had sent it all, is gone. blocked -> done (reopen if ntcon stalls again).

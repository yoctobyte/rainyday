---
id: 0118
type: bug
area: proc
prio: 35
parent: 0083
blocked-by:
owner:
created: 2026-12-12
summary: intermittent: ntcon never prints its 'wait N, keys' line; ptyrun kills it at 30 s
---

# 0118 ntcon's key test stalls now and then (suite: status 124 after 'a buffer taller than the window right')

Seen twice on 2026-12-12 in the plain suite, with the host at load 16-20: once during 0111 (before any 0117 code) and once with 0117 part 2 (ntcon runs before nthost, and the new look code is idle until a settings message comes). ntcon.out ends after 'a buffer taller than the window right' and never prints 'ntcon: wait %lu, keys ...'. So it stalls between SetConsoleScreenBufferSize back to 80x25, SetConsoleMode(in, 0), writing 'ready for keys', WaitForSingleObject(in, 10 s) and the three key reads. That means fewer than three key events, or a call that never returns. The script (con.in) sends 'x', ESC [A, ESC O P as soon as 'ready for keys' is on the screen. NOT makes the terminal raw when the console attaches (nt_con.c), so the keys are not stuck in a line-mode buffer.

Next: run the ntcon part alone in a loop under load, with NOT verbose, to see the key events NOT makes from the pty bytes (a split ESC sequence?) and where the thread waits.

Done when: the cause is fixed; 20 ntcon runs under load without a stall.

## Log

- 2026-12-12: opened.
- 2026-12-12: Cause: the test harness, not NOT. ptyrun gives each 'wait' 10 s, counted from when the step starts. The first wait ('ready for keys') starts with the program, so on a loaded host (load 16-20, the VM starved) ntcon's earlier steps can take more than 10 s to reach it. ptyrun then stops its script and never sends the keys; ntcon times out its 10 s WaitForSingleObject and blocks in ReadConsoleInput; ptyrun kills it at 30 s and returns 124. ptyrun's 'never saw' line went to stderr, which the suite didn't capture. Evidence:
- 12 loop runs in the VM with two CPU hogs: all passed, 7-8 s each.
- With PTYRUN_WAIT_MS=2000, run 1 reached the keys inside 2 s and run 2 reproduced the exact signature: status 124 at 30 s, ntcon.out ending at 'a buffer taller than the window right', ptyrun saying 'never saw "ready for keys"'.
Fix: ptyrun takes PTYRUN_WAIT_MS (default 10 s as before); rulswtest gives ntcon's two ptyrun runs 25 s a wait (45 s for the program, 60 s overall) and prints ptyrun's stderr as 'rulsw: app ntcon ptyrun>'.
- 2026-12-12: open -> done. harness: ptyrun's wait 10 s on a loaded host; 25 s for ntcon, its stderr shown

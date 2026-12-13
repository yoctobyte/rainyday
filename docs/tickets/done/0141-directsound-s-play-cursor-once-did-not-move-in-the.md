---
id: 0141
type: bug
area: dev
prio: 40
parent: 
blocked-by:
owner:
created: 2026-12-13
summary: One suite run (2026-12-13, at d1d58ac's change) printed 'rulsw: ntaudio: DirectSound played 0, cursor moved 0, stopped 1' where the suite expects 'cursor moved 1': the DirectSound play cursor did not move during the test's wait. The rerun passed. Not chased yet; 0118 and 0127 were 'timing flakes' that turned out real bugs.
---

# 0141 DirectSound's play cursor once did not move in the suite

What and why.

Done when: 

## Log

- 2026-12-13: opened.
- 2026-12-13: A real bug, as 0118 and 0127 were: not-audio's file backend (the suite's: samples kept for the hash checks) took samples as fast as they came, unlike a card or the null sink, which take them at the pace they play. DirectSound's 0.5 s buffer then played out in 93 ms, under two of the test's 50 ms polls, so a busy host could leave the cursor unseen. Fixed: the file backend keeps the samples and takes them at the null sink's pace (not/not-audio.c). ntaudio now also says whether the buffer took its time (200 ms to 3 s), which the suite needs, and its time for the record. Measured: old not-audio 93 ms, 'took its time 0', suite FAILED on the new line; fixed 516 ms, suite PASS.
- 2026-12-13: open -> done.
- 2026-12-13: Follow-up 12-13: the paced file backend made apps-check's mpg123 fail (found running all apps for 0145): the WASAPI stream was still being taken at the real pace when the program ended, so tonecheck (APPPOST) ran before its close line was in audio.log and did not see it. apps-check's mpg123 post now waits for that close (up to 10 s): PASS (both streams 2.0x s, 879/1319 cycles). The suite alone had not shown it.

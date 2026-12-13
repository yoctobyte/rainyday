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

---
id: 0220
type: bug
area: proc
prio: 30
parent: 0200
blocked-by:
owner:
created: 2026-12-26
summary: otvdm's call_exit thread's exit() and an exiting task thread holding the loader lock: otvdm sometimes never ends after a Win16 program WinExec'd a 32-bit one (apps-check win16exec, 0218)
---

# 0220 otvdm's exit hangs now and then after a Win16 program started a 32-bit one

What and why.

Done when: 

## Log

- 2026-12-26: opened.
- 2026-12-26: 12-26: cause found (job 00d7, NOT_TRACE locks): otvdm's own race, not NOT's. WINOLDAP's task (it watched the WinExec'd cmd.exe) takes the Win16 lock back (RestoreThunkLock) and calls ExitThread holding it, so its LdrShutdownThread waits for the loader lock; the Win16 program's task, exiting at the same moment, holds the loader lock in its DLL_THREAD_DETACH (TASK_ExitTask) and waits for the Win16 lock. Windows' loader holds its lock over thread-detach as well, so the race is there too. user/win16exec.c now waits 3 s after its child's file before it ends: 4 of 4 PASS (36dc 523a 3b0c 77bf); win16exec back in apps-check's default set. Upstream (winevdm winoldap.c: ReleaseThunkLock before ExitThread) would fix it for real.
- 2026-12-26: open -> done. otvdm's race; the test sidesteps it

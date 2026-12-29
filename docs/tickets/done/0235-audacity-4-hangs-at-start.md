---
id: 0235
type: bug
area: dev
prio: 3
parent: 0152
blocked-by:
owner:
created: 2026-12-29
summary: Audacity 4.0.2 (Qt 6.10): loads, then its main thread waits forever on a handle while a second thread spins on a keyed event (loader lock?)
---

# 0235 Audacity 4 hangs at start

What and why.

Done when: 

## Log

- 2026-12-29: opened.
- 2026-12-29: 12-29: Audacity 4.0.2 (apps-check audacity4; its Qt 6.10.1) loads all its DLLs after today's loader work (not-winrt's icu.dll for its bundled Windows icuuc.dll, which forwards to icu; impfix's 160 descriptors: its program imports 87 DLLs). Then it opens no window; 120 s, killed. NOT_TRACE=open: its last lookups are api-ms-win-core-fibers-l1-1-2.dll and kernelbase.dll (the VC runtime's probes), then nothing; it never lists its platforms folder (so not 0234). NOT_TRACE=NtWait*,...: the main thread (780/780) waits in NtWaitForSingleObject(0x9c, no timeout) and never returns; thread 786 loops in NtWaitForKeyedEvent(0x28) -> STATUS_TIMEOUT, ReactOS's critical-section wait (the loader lock?). Likely a DllMain-time wait for a thread that needs the loader lock. Next: trace NtCreateThread (not Ex: ReactOS's RtlCreateUserThread) and NtCreateEvent to name 0x9c; find which DLL's init runs then (NOT_TRACE=open with the DLL order); compare how Windows lets it on (a thread made with SKIP_THREAD_ATTACH?).
- 2026-12-29: 12-29 later (job 20261229-132641-34f6, NOT_TRACE=NtCreateThread,NtCreateEvent,...): the main thread creates two events (0x94 manual, 0x98 auto), a thread (NtCreateThread -> handle 0x9c, closed again at once), then an auto-reset event that reuses 0x9c, and waits on it for good. Thread 786 waits with NtWaitForKeyedEvent on an address in its own stack, looping on STATUS_TIMEOUT: ReactOS's SRW lock / condition variable wait, so an idle worker, not the loader lock (the earlier guess was wrong). So the main thread waits for an event nobody sets; who should set it is still unknown (the caller's address looked like ntdll+0x2018c, but that value is a register in the trace, not a return address). Next: NOT_TRACE=exception plus a stack dump of the main thread when apps-check gives up (NOT has none yet: worth adding: dump each thread's stack at a hung process's kill), then symbolize against the program's and ReactOS's DLLs.
- 2026-12-29: 12-29: cause found. SIGUSR2 dump (APPDUMP=1): the main thread is in RtlEnterCriticalSection from ntdll_vista's TpAllocWait (QLocalSocket -> QWindowsPipeReader -> CreateThreadpoolWait). ntdll_vista links its own copy of sdk/lib/rtl/wine/threadpool.c (rtl_vista), whose waitqueue/timerqueue/ioqueue locks are zero under __REACTOS__ and set only by RtlpInitializeThreadPooling, which only ntdll's loader calls, for ntdll's copy. LockCount 0 = held: the first Vista-style thread-pool wait, timer or I/O object deadlocks. Patch 0083: ntdll_vista's DllMain calls it. Tree sys-af (0082, 0083) to build.
- 2026-12-29: 12-29: on tree sys-af (0082, 0083), job 20261229-144346-1bce: Audacity 4 gets past the thread pool and goes on to Qt's platform plugin search, where it stops as KeePassXC does (0234). This hang is fixed.
- 2026-12-29: open -> done. ReactOS 0083 (ntdll_vista's thread pool locks initialized); Audacity 4 goes on to 0234

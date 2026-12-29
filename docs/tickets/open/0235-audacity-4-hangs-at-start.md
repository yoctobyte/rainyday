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

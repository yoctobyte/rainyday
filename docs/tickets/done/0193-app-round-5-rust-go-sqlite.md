---
id: 0193
type: umbrella
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-23
summary: App round 5: new language runtimes and a database: ripgrep (Rust's std), fzf (Go's runtime), Java (HotSpot), sqlite3 (WAL: shared memory, byte-range locks); the 15-app batch had stopped finding gaps
---

# 0193 App round 5: Rust, Go, SQLite

What and why: the round-1..4 batch (15 apps) ran clean on 12-23 (seven 20261223-145039-829d: no call NOT lacks). New gaps need programs that use Windows differently: Rust's std (Windows 8 API sets: WaitOnAddress, ProcessPrng), Go's runtime (its own threads, timers and I/O, kernel32 only) and SQLite's WAL (a mapped -shm, locks between processes). Qt 6 (KeePassXC) stays out: Windows 10 DLLs (0152).

Done when: apps-check ripgrep, fzf, sqlite and java pass.

## Log

- 2026-12-23: Number 0193: the kernel tree's local tickets run to 0192 (told rainyday). not-winrt gains api-ms-win-core-synch-l1-2-0.dll (54 of the set's names, forwarded to Rainyday's kernel32) and bcryptprimitives.dll (ProcessPrng over BCryptGenRandom, RtlGenRandom as fallback): ripgrep imports both. First run: seven 20261223-161007-2e95.
- 2026-12-23: ReactOS patch 0045: GetQueuedCompletionStatusEx (a stub; Go's netpoller died). Rebuilt as sys-i (seven 20261223-162614-400f): fzf, sqlite, ripgrep PASS. ripgrep's GetConsoleScreenBufferInfo probe on its redirected stdout now STATUS_INVALID_HANDLE in NOT (4a8e6e5). seven-run's default tree: sys-i.
- 2026-12-23: ReactOS patch 0046: RaiseFailFastException (a stub for 0x603+: jvm.dll did not load). Rebuilt as sys-j (seven 20261223-170111-5348): java PASS (Temurin 21.0.5's server VM: the thread pool, NullPointerException from a fault, StackOverflowError through its guard pages, a file, a loopback socket). seven-run's default tree: sys-j.
- 2026-12-23: Done: on sys-j (0045, 0046) the suite and apps-check ripgrep, fzf, sqlite and java all PASS (seven 20261223-172716-d049).

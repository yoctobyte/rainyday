---
id: 0170
type: bug
area: proc
prio: 60
parent: 
blocked-by:
owner:
created: 2026-12-22
summary: a long system call that yields still shuts every other CPU out while its caller is alone on its own
---

# 0170 yield() keeps the big lock from the other CPUs

`yield()` queues its caller and goes to `scheduler()`, which gives the big
lock up only when it finds nothing to run. A caller alone on its CPU is
found again at once, so the lock is never free: another CPU that wants it
(any system call) waits for the whole call, although the call "gives the CPU
up now and then". `syscall_break()` ends in the same `yield()`.

Seen with mincoretest (256 GiB mapped, a child counting getppid calls):

- x86-64, KVM on seven, `-smp 2`: 3 of 3 runs, the child at 0% of its rate
  during the call. The test says ok all the same: the call takes 0.06 s and
  it only looks at the rate from 0.5 s on. With `-smp 1`: 87-95%.
- aarch64, TCG, `-smp 2`: 0.51 s, 35 calls/s against 80177/s before: FAIL.

Idea (not tried): count the CPUs waiting in `bkl_lock()`; in `yield()`, if
there are any, unlock and wait (bounded) until one has taken it, then lock
again. Just unlocking is not enough: with an exchange lock the CPU that let
go mostly wins it back. Nobody waiting: no cost.

On one emulated ARM CPU the test is borderline besides (0-16% where 5% is
wanted): the call yields every 4 GiB, some 11 ms apart there; by time
(`syscall_break()`) would do better. Found from 0167.

Done when: with two CPUs the child keeps a fair share during the call
(mincoretest looks at the rate however short the call), and 0157's
ping-pongs are no slower.

## Log

- 2026-12-22: opened.
- 2026-12-22: open -> done. fixed: bkl_lock counts its waiters; bkl_handover (yield, and syscall_break at each break) keeps off the lock for an eighth of its hold since the last handover (20 us .. 1 ms) when any wait. x86-64 KVM on seven, -smp 2, 3 runs: mincoretest's child at 11-15% of its rate during the call (was 0%), the test now looks from 20 ms; -smp 1 84%. 0157's ping-pongs no slower (pipe 7.8-11.3 us a round against 13.0 before, futex 0.75-2.9 us against 2.1). aarch64 builds; its TCG run not checked yet.
- 2026-12-22: aarch64 checked (from 0167): the handover alone brought 35 calls/s to 1500-2000 at -smp 2 under TCG, still under the 5% wanted, as mincore offered the CPU only every 4 GiB (11 ms there: over a tick, and a handover is 1 ms at most). It now calls syscall_break() every 64 MiB: ARM 39-59% of the rate with 1 CPU, 7-17% with 2 and 4; x86-64 KVM 49-54% with 1, 2 and 4. mincoretest's own flaw besides: 513 pages resident when the mapping's address fell so that page 5 got a 2 MiB page (about 1 run in 100); it asks for none now.

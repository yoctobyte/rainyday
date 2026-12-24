---
id: 0192
type: umbrella
area: proc
prio: 60
parent: 
blocked-by:
owner:
created: 2026-12-23
summary: Split the big kernel lock where measurements show contention: measure first, hot paths out of it, then per-subsystem locks; a build option keeps the single lock.
---

# 0192 Beyond the big kernel lock: many-core scaling

Rainyday is SMP, but the kernel runs under one big lock (arch/common/smp.c:
bkl_lock, released on sleep, handed over since 0170). User code and the
userland drivers' threads run in parallel; time inside the kernel does
not. With a kernel share k per CPU, the lock caps a machine at about 1/k
CPUs. Userland drivers raise k for I/O (each I/O crosses the kernel once
more than on Linux). The boxes we use have 4 cores at least (the NUC 4
threads, borg 8, plexus 12, seven more): this matters for parallel builds,
multi-stream networking, servers (0164) and many cores.

The owner (2026-12-23): an umbrella; a build option, since with 4 cores
or fewer the finer locks may only add overhead. Not to wait for all the
CPU ports (0167), see the order below.

Plan, each step its own ticket:
1. Measure: the lock's wait and hold time per system call and per
   holder, by a build option (BKLSTAT=1, a /proc file), at 1, 2, 4 and 8
   CPUs: a parallel build, multi-stream TCP, the USB and GPU driver
   paths, pipes and futexes. On seven (many cores, KVM), and the NUC.
   Decides whether and where the rest goes.
2. The hottest calls off the lock, where step 1 points: likely futex,
   time, pipe and socket reads and writes, the gate path between the
   kernel and the driver processes.
3. A lock per subsystem, the big lock kept around what is not split yet
   (Linux's way): the scheduler with per-CPU run queues, memory with
   per-CPU page caches, files and the page cache, the network.
Throughout: a lock-order checker (as Linux's lockdep) from the start;
the units at 4 and 8 CPUs; long stress runs on seven; aarch64 as well as
x86-64, since x86's strong memory order hides missing barriers.

Build option: the new locks are written once, through asm/spinlock.h's
portable type. BIGLOCK=1 (the default until the numbers say otherwise)
makes them compile to nothing, so a small box keeps today's kernel
exactly; BIGLOCK=0 builds the split kernel. Both are built in regress.

Order against the ports: start now, alongside them. The split is
portable code; a port needs only its asm/spinlock.h and asm/atomic.h
(small), and aarch64 is already there to catch ordering bugs x86 hides.
Ports after aarch64 add their primitives as they come.

Done when: step 1's numbers are in; each hot path step 1 found is off the
lock, or the numbers show it need not be; BIGLOCK=0 passes the units at 8
CPUs on x86-64 and aarch64, with a parallel build on seven at least 1.5x
faster at 8 CPUs than BIGLOCK=1, and BIGLOCK=1 no slower than today.

## Step 3, the scheduler off the big lock: design for the owner's decision

Not started: it is the riskiest change of the umbrella. What step 2 showed:
calls that need no lock scale (getpid 2.6M -> 15.6M calls/s from 1 to 8
CPUs). A futex wake without the lock gains nothing (ping-pong pairs 304k /
581k / 468k rounds/s at 1/4/8 CPUs with CONFIG_BIGLOCK=n, against 258k /
840k / 485k with y), because every sleep and every wake-up still goes
through scheduler() and sched(), which run under the big lock. Pipes,
sockets and epoll run into the same wall. So step 3 comes first, before
any more calls come off the lock.

What changes (CONFIG_BIGLOCK=n only; y stays today's kernel):
1. Per-CPU run queues. Each CPU's queue gets its own lock, rq_lock[cpu],
   in place of the one rq_head and sched_lock. A wake puts the thread on
   its last CPU's queue (or an idle CPU's) and sends an IPI. An idle CPU
   steals from the busiest queue. cpus_allowed, the nice skips and the
   real-time pick stay per queue. Real-time threads: a global look first
   (rarely contended).
2. scheduler() and sched() without the big lock. A thread that sleeps or
   yields lets the big lock go if it holds it, switches under its CPU's
   rq_lock, and takes the lock back on the way into the call that needs
   it. The big lock stops being handed across swtch.
   The danger is that the lock's holder today is "the CPU", and code
   assumes nothing else runs while it sleeps. Today, a thread on its way
   to sleep holds the big lock until its CPU's scheduler has switched it
   out. That is what keeps a woken thread from running on two CPUs at
   once (see sleep_until_flag). With per-CPU queues this guarantee is
   needed another way: an on_cpu flag cleared only after swtch (Linux's
   p->on_cpu), which a waker on another CPU waits for before running it.
3. The sleep/wake API stays as it is (sleep_until, wakeup, poll_wake_key,
   sleep_until_flag). Only its inside changes, so the ~200 callers do not
   change. Those that test a condition before sleeping still do so under
   the big lock, so their lost-wakeup safety is the same as today.
4. Then, one by one, with their own locks: futex wait (a private one
   needs only fw_lock, then the sleep), pipes (a pipe lock; copies by
   nofault user access, falling back to the big lock when a page is
   missing), then sockets and epoll (net/ is rainyday-2's: agreed with
   them first).

Lock order (lockdep-like checks in spin.h with CONFIG_BIGLOCK=n: the
order recorded per CPU, a panic on a wrong one): big lock -> object
locks (fw_lock, a pipe's, an epoll's) -> rq_lock[cpu] (two at once only
when stealing, lower CPU first). Never sleep holding a spinlock. The
kernel runs with interrupts off, so no IRQ-safe variants are needed.

Constraints from other work:
- Descriptor tables (rainyday-2's 0196): an fdtable's arrays move and are
  freed at once when it grows. A lookup without the big lock must not
  keep &fdt->files[x] across a call, and needs a grace period or
  reference before 4 (pipes) can look up fds without the lock.
- KPTI and the userland drivers' gate paths: no change.
- The ports: rq_lock uses spin.h's portable atomics. aarch64, riscv64
  and ppc64le have weak memory ordering, so the units run there with
  CONFIG_BIGLOCK=n too.

Risks:
- Lost or doubled wakeups, and a thread running on two CPUs:
  futexstress, plus new tests (a wake storm over sleepers on many
  chans, cross-CPU yield/wake ping-pong, signal and ptrace stops during
  sleeps).
- Starvation and unfairness from the per-CPU queues: speedtest,
  sleeptest and nice tests at 8 CPUs.
- Deadlock from a wrong lock order: the order checker.
- Code that reads another process's state with the big lock "as a
  freeze", for /proc and ptrace: those readers are audited by grep for
  ->state, ->on_rq and ->cpu.

Test plan, each stage: the full quick list (about 150 units) at 1, 4 and
8 CPUs on gcc and pxx with CONFIG_BIGLOCK=n, and the default y unchanged.
futexstress and scaletest every time. kernelhost's 40-minute soak at 8
CPUs. aarch64's units with n. Then a NUC boot (real hardware) before
anyone turns n on by default.

Size: about 600-900 lines changed in proc.c, smp.c, futex.c and spin.h,
plus the tests. Two or three days of careful work in stages, each
committed with BIGLOCK=y untouched.

Decision wanted: go for step 3 (in stages, BIGLOCK=n only), or stop the
umbrella at step 2 for now. Step 2 already gives the calls that need no
lock and keeps the default kernel as it is.

## Review brief (for a fresh session, 12-24)

A code review of CONFIG_BIGLOCK=n before more is built on it: the work
below was found correct by tests one bug at a time, and the last bug found
was a class (code assuming "on a wait list" means "asleep"), so look for
more of each class rather than re-running tests. The default build (y)
should be unchanged by all of it: check that too.

Commits: 7e6159bf (stage A: scheduler without the lock; the x86-64 TLB
flush_pml4 fix), 02e79fdb (stage B: private futex wait without the lock;
proc_wake_sleeper; sleep_until_flag's second signal look), b5a3d75f
(private futex spin), 321205ad (the spin in wait_sleep for every futex
wait, the lock let go; do_requeue and first_waiter counting waiters not yet
asleep), aee0878b (pipe reader spin).

Questions to answer, each with the code that settles it:
1. The scheduler without the lock (proc.c scheduler, sched, user_return,
   proc_free, on_cpu): can a process run on two CPUs, be freed while a CPU
   still switches from it, or be lost (runnable, never picked: the idle
   path's idle flag, the last look, smp_kick)? Is on_cpu's release/acquire
   enough on weakly ordered ports (aarch64, ppc64le, riscv)?
2. Every place that decides by p->state == P_SLEEPING, or by a waiter being
   asleep, from code that may now race with a waiter that is on a list but
   still running (lock-free futex wait, futex/pipe spin with the lock let
   go): grep P_SLEEPING and the wait lists (futex.c, proc.c wakeup, signal.c,
   ptrace.c, sysrq.c). 321205ad fixed two; are there others?
3. Fields read or written without the big lock now (state, chan,
   futex_woken, fq/nfq, sig_pending, on_cpu, wake_tick): each one's lock,
   or why none is needed.
4. Letting the lock go in the middle of a call (wait_spin, pipe_spin_read,
   sched's drop and retake): does any caller rely on the lock being held
   across that point (state read before, used after; a pointer into
   something the lock kept alive: fdtables move when they grow, see 0196)?
5. futex_wait_nolock's key is (mm, address) without the lock: can the mm go
   while a waiter is on a list (exec, exit of the last thread)?
6. pollwaketest failed once at 8 CPUs with n: a pipe poller woken once per
   round of the parent's loop (299 times). Not reproduced in 10 runs since.
   What can wake every poller, or that one, once per eventfd change or
   another pipe's write?

7. Since b4cf904d (rainyday-2's night branch on main): ext2 and the block
   cache have locks of their own, struct file and socket paths changed,
   and close(2) can sleep (SO_LINGER with a time). Do those new locks nest
   correctly with the big lock and sched_lock when n lets the big lock go
   in a sleep or a spin? Does anything there still rely on the big lock
   (buf->io, buf->seq and ext2's elock did, before)?

Write findings here; fix only with a test that fails first where possible.

## Log

- 2026-12-23: opened.
- 2026-12-23: Step 1, first numbers: the kernel built on Rainyday (tools/kernelhost.sh KPROF=1, gcc kernel, frozen pxx fa121ca7f934, make -jN at -smp N, KVM on seven; output byte-equal to the host's build each time). make's seconds: 1 CPU 124, 2 61, 4 35, 8 24 (2.03x, 3.54x, 5.17x). Seven's native Linux, the same build: -j2 51.7 s, -j4 26.0, -j8 14.2 (2 -> 8: 3.65x; Rainyday 2.54x). The big lock: held 0.64-0.69 s in every run (at 8 CPUs 2.8% of the build's time, so free 97% of it); waits at system call entry 0.002 s (1 CPU), 0.10 (2), 0.14 (4), 0.34 (8). Page faults' time grows with the CPUs (pascal26's ~1500 faults each: 179 us a fault at 1 CPU, 300-460 at 8, while the lock is held 25-42 us of it): about 3 CPU-seconds at 8 CPUs, of 192 (8 x 24 s). So for a parallel build the lock costs about 2% at 8 CPUs; it is not what keeps Rainyday at 5.2x. The rest of the gap is idle CPUs: to find (wakeup latency of a halted vCPU, the disk's one INTx interrupt (irq 11), make's own serial parts). Caveats: /proc/kprof's table was full (1024 lines), so small entries are missing; a trap's wait for the lock and a waking sleeper's wait are inside the trap's time, not counted as 'lock wait'. tools/kernelhost.sh: KPROF=1; the top-level include/ archived with kernel/ (the uapi headers; it built nothing without them); a frozen pxx copied without git.
- 2026-12-23: decided (the owner let me decide this one, directly): go for the next two measurements: where the 8-CPU build's idle time goes, and a multi-stream TCP plus pipe/futex load at 8 CPUs. The lock split itself only where they show the lock.
- 2026-12-23: Step 1, the second load: user/scaletest (a worker per CPU, 2 s a mode; the same static binary natively on seven, taskset). Rates at 1 / 2 / 4 / 8 CPUs. getppid: Linux 2.26M / 3.89M / 9.04M / 14.0M calls/s; Rainyday 2.02M / 1.59M / 1.00M / 0.86M, the workers waiting for the big lock 8% / 41% / 69% / 76% of their time. Pipe ping-pong pairs: Linux 165k / 170k / 386k / 594k rounds/s; Rainyday 258k / 162k / 128k / 112k (lock waits 1% / 28% / 39% / 46%). futex pairs: Rainyday's numbers are not comparable yet (the 2-CPU run's 1.1M rounds/s means the waiters mostly saw the word change without sleeping). TCP: no numbers, loopback was down in the units' initrd (scaletest now brings it up). So for system-call-heavy loads the big lock does matter, a lot: Rainyday gets slower with every CPU added, 16x behind Linux on getppid at 8 CPUs and 5x on pipes, while the parallel build loses only ~2%. Step 2 is justified, for the calls servers make: first a lock-free path for the calls that touch only the caller's own state, then pipes, futex, sockets and epoll. With BIGLOCK=1 (the default) unchanged.
- 2026-12-23: step 2, first calls: getpid, gettid, get[e]uid, get[e]gid run without the big lock (syscall.c nolock_call/nolock_dispatch; proc->nolock: user_return takes the lock only if it has work: a reschedule, a signal, set_child_tid, a kernel-started process). Not with ptrace, seccomp, tracing, zerowatch, for NT processes or a 32-bit ABI's numbers; kprof still counts them. scaletest's new getpid mode (seven, KVM, gcc kernel): getpid 2.64M / 5.28M / 8.18M calls/s at 1/4/8 CPUs, no lock wait; getppid (under the lock) 1.71M / 1.16M / 1.39M; Linux's getppid 2.26M / 9.04M / 14.0M. Units: 18 on gcc and pxx, KPTI off and on, 1 and 4 CPUs (the version that excluded kprof), then misctest sigtest ptracetest seccomptest kproftest pidnstest on this one. Next: the calls on the caller's own memory map and files (the per-process locks they need), pipes, futex.
- 2026-12-23: step 2, futex wakes: CONFIG_BIGLOCK (Makefile; y, the default, is today's kernel: spin.h's locks compile to nothing). With n: sched_lock (proc.c: the run queue, the sleepers' lists, sleeping <-> runnable) and fw_lock (futex.c: the waiter lists and their keys); a private FUTEX_WAKE / WAKE_BITSET runs without the big lock (futex_wake_nolock, then smp_kick). In both builds a futex waiter now goes on its list before its last look at the word (wait_enter, look, wait_sleep; waitv the same), and a wake sets futex_woken under sched_lock, so a wake between the look and the sleep is not lost; one that took a waiter about to leave with -EAGAIN makes it return 0 instead. An idle CPU looks at the run queue once more before it halts (BIGLOCK=n). user/futexstress: 2 threads a CPU on contended mutexes, a condvar ring, a raw futex ping-pong, a 240 s alarm for a lost wakeup. seven: it and 15 more (futextest misctest sigtest ptracetest smptest pidnstest sleeptest efaulttest speedtest closetest pipesztest tcptest kproftest seccomptest wow64test) pass on gcc and pxx, BIGLOCK=y and n, at 1, 4 and 8 CPUs; aarch64 builds with BIGLOCK=n. Numbers (scaletest futex pairs, gcc): BIGLOCK=y 258k / 840k / 485k rounds/s at 1/4/8 CPUs, BIGLOCK=n 304k / 581k / 468k: no gain yet, the wait side still takes the big lock (and its wake-up goes through the scheduler under it). Next for futexes: FUTEX_WAIT's private path without the big lock (the look and the sleep under fw_lock and sched_lock; the scheduler's pick is still under the big lock, which is the next wall).
- 2026-12-24: 12-24: decided (the owner's 12-23 'you can auto-decide on all of those', 0192 among them): step 3 goes ahead, in stages, behind CONFIG_BIGLOCK=n only; the default kernel (y) stays byte-for-byte the same path. Why: step 2 showed the scheduler under the big lock is the wall for every sleeping call, and the option is undone by not setting it. Each stage committed with y's units passing as before.
- 2026-12-24: 12-24: step 3 stage A: the scheduler without the big lock (CONFIG_BIGLOCK=n only; y unchanged). The run queue stays global under sched_lock (per-CPU queues only if sched_lock is measured to contend). sched() saves the process's state under the lock, lets it go, and takes it again when the process runs on; the loop takes it only for deferred work and a thread's own reaping; a first run takes it in user_return. on_cpu (set at the pick, cleared after the switch back): such a process is not picked elsewhere, and proc_free waits for it. The idle CPU marks itself idle, looks once more (proc_any_runnable for its own CPU), then halts (no more spinning on work another CPU must take). Found on the way, by gdb on a hang that rulswfuzz hit about once in 7-15 runs at 4 CPUs: a TLB release (an address space freed) that a CPU answered after its scheduler had loaded another process's tables meanwhile put the kernel's tables under that process, whose next user access faulted for ever; tlb_service now leaves only the tables the release names (x86-64 smp.c; the common code only flushes). Tests: 40 rulswfuzz runs with no hang; the whole quick list (148) with n at 4 CPUs; 24-25 units on gcc and pxx, n and y, at 1, 4 and 8 CPUs. Speed: no gain yet (gcc 4 CPUs, y -> n: pipe 160k -> 99k rounds/s, futex 627k -> 555k, getpid 6.6M -> 7.0M): every call still takes the big lock and now also lets it go and takes it again around each sleep. The gain comes with the next stages: futex wait, then pipes, without the lock.
- 2026-12-24: 12-24: stage B: a private FUTEX_WAIT/WAIT_BITSET without a timeout runs without the big lock (CONFIG_BIGLOCK=n; nolock_call, futex_wait_nolock). Needed with it: a signal (and PTRACE_INTERRUPT) wakes a sleeper through proc_wake_sleeper, the look at its state under sched_lock, and sleep_until_flag looks for a pending signal again under sched_lock before it sleeps: else a signal sent between a lockless waiter's look and its sleep would wake nobody. A timed wait keeps the lock (the timer list is the lock's). scaletest has a tfutex mode: two threads of one process, private futexes. Tests: 18 units on gcc and pxx, n and y, at 1, 4 and 8 CPUs; the quick list (148) with n at 4 CPUs; 8 units again after the ports' s390x merge. Speed (gcc, seven, two runs each): the lock waits fall to about a fifth (tfutex 4 CPUs: 1.1 s against 5.4 s), but n is still slower: tfutex at 4 CPUs 251k-363k rounds/s with n against 691k-693k with y; at 8 CPUs 343k-463k against 279k-539k; pipe at 4 CPUs 99k-107k against 116k-176k. The lock is no longer what limits a ping-pong; most likely each wake now crosses to another CPU that must be woken from halt by an interrupt (slow nested on seven), where with y the pair tends to stay on one CPU. Next: measure where a wake's time goes (IPI and halt exit against the switch), then decide between a short spin before halting, waking onto the waker's CPU, or per-CPU queues. y, the default, is unchanged.
- 2026-12-24: 12-24: the wake's cost, measured on seven at load ~34 with a temporary switch (not kept) that left out the IPI to an idle CPU on a futex wake, so that the waker's CPU takes the woken thread when it sleeps. Three rounds, y / n / n without the kick, alternating in one job: tfutex 4 CPUs y 371k-902k, n 232k-376k, n without the kick 330k-554k rounds/s; pipe y 52k-137k, n 134k-158k. The spread within one kernel is as large as the differences: no conclusion beyond a hint that the cross-CPU hand-off costs n its ping-pong. To measure on a quiet machine, then: wake-affine (the woken thread to the waker's CPU when the waker is about to sleep) against the IPI.
- 2026-12-24: 12-24: waking onto the waker's CPU tried and dropped (not committed): sched.affine=1 kept a thread made runnable by a futex wake for the waker's CPU for 20 us (other CPUs polled, then took it). Four rounds in one job on seven (load ~20-30), y / n / n affine, 4 CPUs: tfutex 296k-757k / 210k-381k / 99k-163k rounds/s; futex 258k-676k / 345k-491k / 88k-149k; pipe about equal (94k-165k). Affine lost in every round: in a ping-pong the waker returns to its program before it waits again, so its CPU does not take the woken thread within the grace, and the hold is many round trips long. So n's ping-pong deficit is not cross-CPU placement; next to look at: what n's path adds per call (the lock dropped and taken again around sleeps, user_return's first-run lock, the idle CPU's poll and halt), with kprof on a quiet seven.
- 2026-12-24: 12-24: why n lost the ping-pong, and the fix. On a quiet seven (load ~6), 2 CPUs: tfutex y 1.26M-1.79M rounds/s, n 119k-294k, with n waiting for the big lock 0.01 s against y's 1.6-1.7 s: the lock was not n's cost. Idle CPUs that never halt (a temporary switch, not kept) gave n 351k-404k: not the halts either. y's speed came from the lock itself: a FUTEX_WAIT spun for the lock while the other thread was in its FUTEX_WAKE, found the word changed and returned without sleeping; n's waiter got in at once and slept, a sleep, two switches and a wake per round. Fix: futex_wait_nolock spins up to 10 us before it sleeps (on the list already, so a wake meanwhile only sets the flag; a signal ends it; one CPU: no spin), as Linux's adaptive spinning does for its mutexes. One job, y / n with the spin, alternating, seven at load 40-48: tfutex 2 CPUs 250k-1.26M / 2.03M-3.62M, 4 CPUs 301k-854k / 363k-3.59M; shared-memory futex still slower with n (its non-private waits keep the lock); pipe about even. Units: 9 at 1 and 4 CPUs (gcc), 9 at 4 on pxx; smptest failed once (its four-threads timing, load 48), then 5/5.
- 2026-12-24: 12-24: the spin moved into wait_sleep, so every futex wait has it (shared, timed, futex_waitv, PI); a waiter that holds the big lock (a shared futex's wait: its key is the address space's) lets it go while it spins and takes it again before the sleep. Shared-memory futex at 2 CPUs y 354k-1.05M / n 799k-955k rounds/s, 4 CPUs 560k-641k / 828k-847k; tfutex 2.7M-4.2M with n. Found with it, and fixed: do_requeue and first_waiter (the PI unlock's hand-over) took only waiters already asleep. Under the lock a waiter on a list always was; with n one may still be running (stage B's lock-free wait, b5a3d75f's spin), and a requeue left it on the old key to sleep there for ever (units hung at 4 CPUs). Now: any waiter on the list not yet woken. Tests: 10 units at 4 CPUs twice, 8 CPUs once (gcc n), 4 on pxx n, 4 on gcc y. Open: pollwaketest failed once at 8 CPUs with n ('the pipe's poller resumed 299 times by 600 eventfd changes', i.e. once per round of its loop); then 10/10 at 8 CPUs, with and without the spin: rare, cause not found.
- 2026-12-24: 12-24: pipes: a reader about to sleep on an empty pipe stays awake up to 10 us first, the big lock let go, watching the fill (a hint; the loop looks again under the lock). Pipes themselves stay under the lock for now: taking them off means fd lookups without it, and the fd table changes on rainyday-2's night branch (0196). One job, y / n alternating, seven at load ~37: pipe 2 CPUs y 112k-159k / n 286k-367k rounds/s, 4 CPUs 100k-138k / 276k-384k. Tests: the quick list 149/149 with n at 4 CPUs; 7 pipe units on pxx n; i686 and aarch64 build. Left on n's side: writers waiting for room, splice and FIFO opens without the spin; then the syscalls themselves off the lock once 0196 has landed.
- 2026-12-24: the review brief done, by a fresh reader (code only, nothing run). Q1 no double run, use after free or lost thread found; Q2 nothing in futex.c decides by asleep since 321205ad, but the timers did: ticks_work and hr_expire woke by a P_SLEEPING look outside sched_lock, so a timed waiter woken by a lock-free FUTEX_WAKE and already running was made RUNNABLE again (fixed: proc_wake_sleeper). Q3/Q4/Q5 fine as they are (mm kept by its waiters; no pointer the big lock kept across a spin). Q6 not a lock bug: the poll keys are a 64-bit filter, and the eventfd or the other pipe shares the poller's bit about one run in 30 (pollwaketest tries again with new objects). Q7 ext2's elock and the block cache's io/seq still lean on the big lock, safe while no lock-free path reaches them. y unchanged but for do_requeue/first_waiter, which fix a rare y case too. Fixed besides: the pick reads on_cpu with acquire (weak ports); proc_any_runnable skips threads still switching away (idle CPUs had spun with interrupts off, which with the timer bug could deadlock a shootdown); x86's vm_switch stores this_cpu->cr3 before the CR3 load, fenced, and shoot() fences before reading the others' (n only); sleep_until_flag panics on a timeout without the big lock instead of dropping it; smp_kick tries every idle CPU, not only the first (y too: affinity). Sent to the ports session: arch/common/smp.c leave() has the TLB-release bug 7e6159bf fixed on x86 (switches to the kernel's tables though another process's were loaded since), and ppc64le/loongarch64's lazy kernel TLB flush (bkl_taken) is skipped by the lock-free scheduler. Tests: 11 units (futexstress futextest pollwaketest smptest sigtest sleeptest pipesztest ptracetest misctest rulswfuzz cpuweighttest) gcc y and n at 4 and 8 CPUs, pxx n at 4; pollwaketest+futexstress 5 more times at 8 CPUs with n; i686, and aarch64, riscv64, ppc64le, loongarch64, s390x with y and n, build. No test made to fail first for the timer race (a one-tick window).
- 2026-12-24: the ports fixed both port findings (be3383b9: leave() checks flush_pml4; tlb_switching() at vm_switch on loongarch64, ppc64le, mips; tlb_wait fenced and always by message with n). The quick list on ba828196 (y, the default), 4 CPUs: 165/165 on gcc and on pxx.

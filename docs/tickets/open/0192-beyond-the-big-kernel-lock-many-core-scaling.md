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

## Log

- 2026-12-23: opened.
- 2026-12-23: Step 1, first numbers: the kernel built on Rainyday (tools/kernelhost.sh KPROF=1, gcc kernel, frozen pxx fa121ca7f934, make -jN at -smp N, KVM on seven; output byte-equal to the host's build each time). make's seconds: 1 CPU 124, 2 61, 4 35, 8 24 (2.03x, 3.54x, 5.17x). Seven's native Linux, the same build: -j2 51.7 s, -j4 26.0, -j8 14.2 (2 -> 8: 3.65x; Rainyday 2.54x). The big lock: held 0.64-0.69 s in every run (at 8 CPUs 2.8% of the build's time, so free 97% of it); waits at system call entry 0.002 s (1 CPU), 0.10 (2), 0.14 (4), 0.34 (8). Page faults' time grows with the CPUs (pascal26's ~1500 faults each: 179 us a fault at 1 CPU, 300-460 at 8, while the lock is held 25-42 us of it): about 3 CPU-seconds at 8 CPUs, of 192 (8 x 24 s). So for a parallel build the lock costs about 2% at 8 CPUs; it is not what keeps Rainyday at 5.2x. The rest of the gap is idle CPUs: to find (wakeup latency of a halted vCPU, the disk's one INTx interrupt (irq 11), make's own serial parts). Caveats: /proc/kprof's table was full (1024 lines), so small entries are missing; a trap's wait for the lock and a waking sleeper's wait are inside the trap's time, not counted as 'lock wait'. tools/kernelhost.sh: KPROF=1; the top-level include/ archived with kernel/ (the uapi headers; it built nothing without them); a frozen pxx copied without git.
- 2026-12-23: decided (the owner let me decide this one, directly): go for the next two measurements: where the 8-CPU build's idle time goes, and a multi-stream TCP plus pipe/futex load at 8 CPUs. The lock split itself only where they show the lock.
- 2026-12-23: Step 1, the second load: user/scaletest (a worker per CPU, 2 s a mode; the same static binary natively on seven, taskset). Rates at 1 / 2 / 4 / 8 CPUs. getppid: Linux 2.26M / 3.89M / 9.04M / 14.0M calls/s; Rainyday 2.02M / 1.59M / 1.00M / 0.86M, the workers waiting for the big lock 8% / 41% / 69% / 76% of their time. Pipe ping-pong pairs: Linux 165k / 170k / 386k / 594k rounds/s; Rainyday 258k / 162k / 128k / 112k (lock waits 1% / 28% / 39% / 46%). futex pairs: Rainyday's numbers are not comparable yet (the 2-CPU run's 1.1M rounds/s means the waiters mostly saw the word change without sleeping). TCP: no numbers, loopback was down in the units' initrd (scaletest now brings it up). So for system-call-heavy loads the big lock does matter, a lot: Rainyday gets slower with every CPU added, 16x behind Linux on getppid at 8 CPUs and 5x on pipes, while the parallel build loses only ~2%. Step 2 is justified, for the calls servers make: first a lock-free path for the calls that touch only the caller's own state, then pipes, futex, sockets and epoll. With BIGLOCK=1 (the default) unchanged.
- 2026-12-23: step 2, first calls: getpid, gettid, get[e]uid, get[e]gid run without the big lock (syscall.c nolock_call/nolock_dispatch; proc->nolock: user_return takes the lock only if it has work: a reschedule, a signal, set_child_tid, a kernel-started process). Not with ptrace, seccomp, tracing, zerowatch, for NT processes or a 32-bit ABI's numbers; kprof still counts them. scaletest's new getpid mode (seven, KVM, gcc kernel): getpid 2.64M / 5.28M / 8.18M calls/s at 1/4/8 CPUs, no lock wait; getppid (under the lock) 1.71M / 1.16M / 1.39M; Linux's getppid 2.26M / 9.04M / 14.0M. Units: 18 on gcc and pxx, KPTI off and on, 1 and 4 CPUs (the version that excluded kprof), then misctest sigtest ptracetest seccomptest kproftest pidnstest on this one. Next: the calls on the caller's own memory map and files (the per-process locks they need), pipes, futex.
- 2026-12-23: step 2, futex wakes: CONFIG_BIGLOCK (Makefile; y, the default, is today's kernel: spin.h's locks compile to nothing). With n: sched_lock (proc.c: the run queue, the sleepers' lists, sleeping <-> runnable) and fw_lock (futex.c: the waiter lists and their keys); a private FUTEX_WAKE / WAKE_BITSET runs without the big lock (futex_wake_nolock, then smp_kick). In both builds a futex waiter now goes on its list before its last look at the word (wait_enter, look, wait_sleep; waitv the same), and a wake sets futex_woken under sched_lock, so a wake between the look and the sleep is not lost; one that took a waiter about to leave with -EAGAIN makes it return 0 instead. An idle CPU looks at the run queue once more before it halts (BIGLOCK=n). user/futexstress: 2 threads a CPU on contended mutexes, a condvar ring, a raw futex ping-pong, a 240 s alarm for a lost wakeup. seven: it and 15 more (futextest misctest sigtest ptracetest smptest pidnstest sleeptest efaulttest speedtest closetest pipesztest tcptest kproftest seccomptest wow64test) pass on gcc and pxx, BIGLOCK=y and n, at 1, 4 and 8 CPUs; aarch64 builds with BIGLOCK=n. Numbers (scaletest futex pairs, gcc): BIGLOCK=y 258k / 840k / 485k rounds/s at 1/4/8 CPUs, BIGLOCK=n 304k / 581k / 468k: no gain yet, the wait side still takes the big lock (and its wake-up goes through the scheduler under it). Next for futexes: FUTEX_WAIT's private path without the big lock (the look and the sleep under fw_lock and sched_lock; the scheduler's pick is still under the big lock, which is the next wall).

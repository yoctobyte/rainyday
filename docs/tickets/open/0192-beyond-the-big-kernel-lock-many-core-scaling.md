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

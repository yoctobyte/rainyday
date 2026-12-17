---
id: 0157
type: feature
area: proc
prio: 45
parent: 
blocked-by:
owner:
created: 2026-12-17
summary: rulswbench (a do-nothing NOT) measures the kernel's round trip; a halted vCPU's IPI wake doubled it on 2 CPUs; clock_ns's divisions and IRETQ were a third of a null syscall
---

# 0157 The kernel's share of an NT call: idle CPUs poll before halting, clock_ns without divisions, SYSRET

Poke (12-17): profile the kernel side of the NOT suite. NOT's own timings (0155) leave about 11 us of a 26 us NT call to the kernel: the trap, the forward, the wakeups.

user/rulswbench: a NOT that answers at once (RULSW_DONE), a child making 100000 null NT calls. It measures per call, served three ways (poll+read+write, a blocking read, batches of 16). Baselines: getppid, an 80-byte read of /dev/zero, a poll of one ready file, a pipe's round trip. kprof's report for the poll way is printed between KPROF-BEGIN and KPROF-END. Run with `QEMU_EXTRA="-smp N" APPEND=" " WORK=dir KEEP=1 tools/units.sh KERNEL rulswbench`, then grep the console.

Found (pxx kernel, debug options on, plexus loaded, so the ratios matter more than the absolute times):
1. 2 CPUs were twice as slow as 1: poll 44.6 against 20.9 us, read 26.4 against 13.6. Each answer wakes the client on the other CPU, which has halted, and a halted vCPU's IPI wakeup costs tens of us.
2. A null syscall (getppid) takes 1.16 us on the pxx kernel and 0.56 us on gcc's; Linux under KVM takes about 0.1 us. On gcc's kernel, rdtsc stamps put about 1000 cycles in C: the lock and acct_enter 185, ticks_catch_up 138, dispatch 165, signals 112, acct_kernel 134, and the rest about 50 each. clock_ns runs three times per call, each with two 64-bit divisions. Entry and exit take about 700 cycles more, IRETQ the bulk of it.
3. The pxx-built kernel is twice gcc's everywhere: 0158.

Fixed here:
1. An idle CPU stays awake 50 us (IDLE_POLL_NS, smp.c) before it halts, watching its idle flag. smp_kick sends no IPI to a CPU that is polling. The ordering is Dekker-style: the kick clears idle and then reads polling; the poller clears polling and then reads idle, so no wakeup is lost.
2. clock_ns divides by the TSC rate through a reciprocal (mulq), exact (the estimate is corrected).
3. A syscall returns by SYSRET when the frame is what SYSCALL left (rcx = rip, r11 = rflags, user CS and SS, no RF or TF, rip below 2^47); otherwise by IRETQ, as before.

Done when: the quick list passes on the pxx kernel and smptest passes on 2 CPUs, with rulswbench's numbers logged.

## Log

- 2026-12-17: opened.
- 2026-12-17: pxx kernel, units VM, debug options on, 2 CPUs, before -> after: null NT call poll+read+write 44.6 -> 20.9 us, blocking read 26.4 -> 11.9; getppid 3.97 -> 1.15, pipe round trip 21.7 -> 15.6. 1 CPU, no debug options: getppid 1.26 -> 1.05, poll way 17.7 -> 14.3. The quick list passed 132/132 (1 CPU); smptest, pollwaketest, timextest, sleeptest, ptracetest, seccomptest, rtsigtest, sigbustest, pipesztest, vdsotest and rulswbatchtest passed on 2 CPUs. Left: the remaining C path (acct, signals, dispatch: about 100 to 180 cycles each) and 0158 (pxx).
- 2026-12-17: open -> done. IPI-free handoff, division-free clock, SYSRET; the rest is 0158 and small pieces

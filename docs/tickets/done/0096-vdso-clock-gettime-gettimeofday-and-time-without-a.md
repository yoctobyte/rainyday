---
id: 0096
type: feature
area: proc
prio: 30
parent: 
blocked-by:
owner:
created: 2026-12-10
summary: clock reads are plain system calls (about 4 us in the VM; getppid about 1.1 us); a vDSO with a vvar page makes clock_gettime/gettimeofday/time user-space reads, time namespaces included
---

# 0096 vDSO: clock_gettime, gettimeofday and time without a system call

rainyday-userspace measured (0085, in the KVM test VM): clock_gettime
costs about 4 us and getppid about 1.1 us. Rainyday has no vDSO, so every
clock read is a full system call. NOT and Wine read the clock often (NT
calls, timeouts), and so do most event loops.

Linux's shape: AT_SYSINFO_EHDR points at a small ELF (vdso) mapped into
every process, plus a read-only vvar page the kernel updates on each tick:
a sequence counter, the base time per clock, and the TSC values to
interpolate from (invariant TSC only; fall back to the system call
otherwise). Exported: __vdso_clock_gettime, __vdso_gettimeofday,
__vdso_time, __vdso_clock_getres, __vdso_getcpu. musl and glibc pick them
up from the auxv.

Time namespaces (0095): a process inside a namespace with nonzero offsets
needs a vvar page of its own (Linux swaps in a timens page), or its vDSO
falls back to the system call. The latter is fine to start with.

Also worth a look while measuring: 1.1 us for getppid is slow for KVM
(Linux is under 0.1 us); see where the syscall entry and exit spend it
(0060 did pipes).

Done when: a process's auxv has AT_SYSINFO_EHDR; clock_gettime for
REALTIME/MONOTONIC/BOOTTIME (and the COARSE ones) makes no system call
(checked by a test that counts them, or by timing); results match the
system call's, never go backwards, and follow settimeofday/adjtime and
time-namespace offsets.

## Log

- 2026-12-10: opened.
- 2026-12-10: open -> done. kernel/vdso.c, arch/x86_64/vdso.S (CONFIG_VDSO, on in pc and microvm): clock_gettime (REALTIME, MONOTONIC, RAW, the COARSE ones, BOOTTIME, the ALARM ones, TAI), gettimeofday, time; others and CPU clocks fall back. The ELF is built at boot around the assembled code (pxx: no gcc needed). A process in a time namespace other than the first maps a vvar page whose mode sends it to the system call. user/vdsotest 16/16 (gcc and pxx kernels; static glibc finds it itself). Cost in the KVM VM: gcc kernel vdso 79 ns vs system call 719 ns; pxx kernel 280 ns vs 4387 ns. So the 4 us syscall is mostly pxx's code (gcc's kernel 6x faster on the same path): a pxx-codegen matter, not this ticket's.
- 2026-12-10: Correction: rainyday-userspace's 4 us was measured on the gcc kernel (gcc-ntsync, inside rulswtest's APP mode, host load ~22), not the pxx kernel. So the line above blaming pxx's code for it is wrong. In vdsotest's quiet VM the gcc kernel's system call costs 719 ns and the pxx kernel's 4387 ns; their 4 us is most likely host load, not the kernel's path.
- 2026-12-11: Regression found 12-11 (ticket 0082's log): static rump drivers (rumpusb, rumpnic) crashed at start, because librumpuser took the vDSO's second link-map entry for a dynamic program. Fixed in drivers/ (dlopen wrapped). Other static glibc programs that use dlopen(NULL) with dlinfo heuristics could meet the same.

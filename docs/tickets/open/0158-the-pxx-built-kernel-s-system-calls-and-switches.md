---
id: 0158
type: bug
area: build
prio: 40
parent: 
blocked-by:
owner:
created: 2026-12-17
summary: rulswbench on the same tree: getppid 1.26 against 0.56 us, a pipe's round trip 15.7 against 8.4, a null NT call 11.8 against 7.1; pxx's code generation, not the kernel's
---

# 0158 The pxx-built kernel's system calls and switches take twice the gcc-built kernel's time

Found under 0157. Same tree, built `make -C kernel` (pxx, the default) and `TOOLCHAIN=gcc CC=gcc`, in the units VM, 1 CPU, no debug options (APPEND=" "), user/rulswbench:

| | pxx | gcc |
|---|---|---|
| getppid | 1.26 us | 0.56 |
| read 80 bytes of /dev/zero | 1.69 | 0.72 |
| poll of one file | 1.23 | 0.68 |
| pipe round trip | 15.70 | 8.36 |
| NT call, poll+read+write | 17.68 | 9.60 |
| NT call, blocking read | 11.75 | 7.09 |

Every kernel path is about twice as slow, so this is pxx's code generation, not one kernel function. The pxx repo is not ours to edit (the pxx sessions own it): this ticket carries the numbers and, later, a pxx version that closes the gap.

Done when: a pxx build comes within 20% of gcc's on rulswbench's baselines.

## Log

- 2026-12-17: opened.
- 2026-12-17: pxx session (12-17): noted, not picked up now (C++ frontend work); general codegen speed is what pxx's off-by-default register allocator work is for; the rulswbench recipe passed on to whoever takes perf.
- 2026-12-23: pxx's flags tried from the kernel's side (arch.mk's new PXXOPT, empty by default: the build unchanged): -O3 against the default -O2, same tree, seven, rulswbench's pipe round trip: gcc 6.67 us, pxx -O2 14.35, pxx -O3 13.92 (3%; misctest, closetest, tcptest, pipesztest, kvmtest pass on -O3; image 1.93 MB against -O2's 1.95). No flag closes it: the gap is pxx's code generation (its register allocator, the pxx session's), as said. PXXOPT stays for measuring pxx versions.
- 2026-12-23: the gap made into cases pxx can use. Per-function sizes of the two kernels on the syscall and pipe path (nm): syscall_run 9 bytes against 100, fd_get 33/126, sleep_on 11/35, acct_kernel 84/174, proc_runnable 89/179; whole kernel 255k instructions against 454k, 15k calls against 20k. tools/pxxcases/ (cases.c, callee.c, run.sh) reduces them to five functions, timed per call (plexus, SCHED_IDLE, loaded: the ratios, not the ns): cross-object call 3.7 ns gcc / 7.5 pxx; fd_get 6.1 / 20.9; acct_kernel 5.8 / 23.5; syscall_run's 8-argument tail call 5.3 / 22.4; pipe_read's ring copy (80 bytes) 125 / 626. What the disassembly shows missing in pxx -O2:
  1. Calls to another object's function go through a pointer in .data (the object has R_X86_64_64 on a slot, `call *slot(%rip)`), not `call rel32` (R_X86_64_PLT32): 9839 of the kernel's 20215 calls. Slower (a load and an indirect branch, which retpolines or IBRS would make far worse), and in the kernel a security matter: about 9800 writable code pointers, each an overwrite-to-hijack target (noted for 0163). The static link could resolve them directly, as ld's GOTPCRELX relaxation does.
  2. Locals and parameters live in stack slots, reloaded for each use (fd_get's f, ring_copy's i, s, head and n), even in leaf loops; only some pointer parameters get callee-saved registers.
  3. Booleans materialised: `f && (f->flags & X) ? 0 : f` becomes setne, movzb, a store to the stack and a reload, then test and branch, twice, instead of two branches or a cmov.
  4. Binary operations through push/pop of %rax (28890 `push %rax` in the kernel against gcc's 188), and redundant zero-extensions (`mov %eax,%eax` after 32-bit ops).
  5. No tail calls: syscall_run re-stores its 8 arguments to the stack and calls, where gcc emits one jmp.
  6. Small static functions not inlined (this_cpu's index: a call per use).
  7. Every function realigns the stack (`and $-16,%rsp`: 3171 in the kernel, gcc 2), and a void function ends by loading an uninitialised stack slot into %rax (acct_kernel: `movslq -0x14(%rbp),%rax`).
  Sent to the pxx session; they file and fix in their repo.
- 2026-12-23: rainyday-2 found the biggest single cause: pxx compiles a switch to a chain of comparisons, so syscall dispatch runs up to 970 instructions before the call (getppid 2519 instructions on pxx, 571 on gcc); a reproduction sent to pxx. Left to pxx (jump tables), the kernel's dispatcher unchanged.
- 2026-12-23: pxx: switch as a binary search on pxx master 4ef89a4fcb (to measure with the next frozen build: rulswbench and tools/pxxcases). No register-allocator flag: the --regalloc prototype was measured on this kernel 12-05 and dropped; its useful part is -O3's (3%, above). A real allocator needs a new instruction selector first (pxx's big project). Next on their side: #1, direct calls or a slot section.
- 2026-12-23: pxx master 4ef89a4fcb's binary-search switch, measured by rainyday-2 (tools/insncount.py, kernel instructions per call): getppid 2519 -> 1673 (gcc 571), read of 80 bytes 3327 -> 2631 (gcc 1047); ten units pass on that kernel. Left: direct calls (#1, pxx's next), then the instruction selector for the rest.
- 2026-12-23: pxx master 0ac8f7f876 (direct calls, R_X86_64_PLT32) measured, one seven job: the kernel's indirect calls through .data slots 9937 -> 0; rulswbench pipe round trip gcc 6.82 us, frozen fa121ca7f934 19.27, 0ac8f7f876 14.47 (-25% in the same run; seven busier than in the 14.35 run above); 12 units pass on it. Left: the slots only called (pxx removing them), then the instruction selector.
- 2026-12-23: pxx 3ebdef6834 (call-only slots dropped): the kernel builds and passes 8 units; .data's function addresses 239 -> 9.
- 2026-12-23: pxx f2d8d94362 (?: branches, void Result load gone, flag test, short copies as moves): 14 units pass; image 1.93 -> 1.91 MB; pipe round trip unchanged within noise (gcc 9.49/7.41 us, 3ebdef6834 13.96/13.17, f2d8d94362 14.04/14.41); pxxcases fd_get 26.5 -> 18.7 ns (gcc 7.1). The remaining 2x is pxx's instruction selector (locals in memory, accumulator temporaries); tail calls asked as the next small one.
- 2026-12-23: pxx: tail calls (#5) parked in their perf ticket, not small (x86-64 call emission interleaves argument setup and call); register-only scope written down there. Nothing else from our list queued; the rest is the instruction selector.
- 2026-12-23: measured again (pxx 1c111634b8, seven, 3 runs each in turn): a pipe's round trip 13.6 to 15.5 us, gcc's 5.9 to 7.6. Counted by the new tools/insncount.py: a getppid is 2519 kernel instructions with pxx, 571 with gcc; a read of 80 bytes 3327 against 1047, a poll 2558 against 812. The largest single part: a C switch is a chain of comparisons in pxx (gcc: a jump table), so the system call dispatcher's ~480 cases cost up to 970 instructions before a call starts. Reproduction outside the kernel (400 cases, case 399: 213 ns against 5; -O3 the same) handed to the pxx session. The rest is code with every local in memory. Nothing changed in the kernel: moving frequent calls to the front would only serve the chain.
- 2026-12-23: pxx 4ef89a4fcb (a switch dispatches by binary search): getppid 1673 kernel instructions (was 2519), a read of 80 bytes 2631 (3327), a poll 2231 (2558); gcc 571, 1047, 812. 10 units pass on the kernel it builds.
- 2026-12-23: pxx 0ac8f7f876 (a call to another object's function is direct): 95 indirect calls left of 9950, the kernel 25 KiB smaller, the instruction counts unchanged. Times on plexus, best of 4 rounds in turn, in us, a busy machine: getppid 0.71 (pxx before both changes), 0.66 (switch), 0.62 (switch and direct calls), gcc 0.21; read of 80 bytes 1.12, 0.87, 0.81, gcc 0.36; poll 0.81, 0.82, 0.77, gcc 0.29; a pipe's round trip 10.8, 10.2, 9.5, gcc 5.9. 10 units pass. Still two to three times gcc's.

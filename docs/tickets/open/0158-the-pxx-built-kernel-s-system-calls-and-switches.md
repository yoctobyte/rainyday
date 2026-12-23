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

# Security proofs

The programs that reproduced findings of `docs/security-audit-2026-11-18.md`
on the gcc kernel (ce614a9). Not regression tests: two of them panic or
hang the kernel. Each ticket that fixes one turns it into a test in `user/`
(its "Done when").

| Program | Finding | Ticket | Result at ce614a9 |
|---|---|---|---|
| `mprotect-write.c` | C1: uid 1000 writes a root-owned 0644 file through mprotect | 0017 | `VULNERABLE` |
| `nt-panic.c` | H1: RFLAGS.NT then syscall, from uid 1000 | 0021 | `panic: unhandled trap` |
| `self-syn.c` | C6: a SYN from the machine's own address to itself (raw socket, root) | 0022 | the machine hangs |

Build with `gcc -O1 -static`, add to a busybox initrd with
`tools/mkroot-busybox.sh`, boot under QEMU (as `tools/units.sh` does).
`self-syn.c` uses eth0's QEMU address, 10.0.2.15.

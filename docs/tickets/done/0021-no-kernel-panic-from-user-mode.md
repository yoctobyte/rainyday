---
id: 0021
type: bug
area: arch
prio: 95
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: RFLAGS.NT then syscall panics; so do a non-canonical RIP from sigreturn or an ELF entry, and a non-canonical FS/GS base.
---

# 0021 No kernel panic from user mode

Audit H1 (NT **reproduced**: `panic: unhandled trap` from uid 1000).

- `MSR_FMASK` (`arch/x86_64/cpu.c:121`) also clears NT (bit 14), and
  IOPL as Linux does.
- RIP checked canonical and below `USER_TOP` in `rt_sigreturn`
  (`arch/x86_64/signal.c:132`), exec (`elf.c:263`, the interpreter's too),
  and, as a backstop, on every return to user mode.
- FS/GS bases checked in `arch_prctl` (`arch/x86_64/thread.c:77`) and
  `clone(CLONE_SETTLS)`.
- A kernel-mode fault that is not a user-pointer fault kills the process
  that caused it where that is safe, rather than `panic("unhandled trap")`
  for anything a user can trigger.

Done when: `user/panictest.c` tries each of these as uid 1000, each in a child: every child gets a signal or an error, and the kernel lives; gcc and pxx.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-18: open -> working. claimed by rainyday
- 2026-11-18: fixed: FMASK clears NT and IOPL too (Linux's set); rt_sigreturn kills on rip >= USER_TOP; exec refuses an entry >= USER_TOP (ENOEXEC); arch_prctl SET_FS/GS and clone(CLONE_SETTLS) refuse a base >= USER_TOP (EPERM, as Linux; arch_tls_ok per arch, any word on Xtensa); user_return checks the pc as a backstop (tf_pc_ok). The 'kill rather than panic for anything a user can trigger' item is left to 0024 (the fault fixups). user/panictest.c (quick list): ok on Linux, gcc and pxx; units 54/54 at -smp 4, make test/test-sh both; ESP32-S3 hello in QEMU.
- 2026-11-18: working -> done.

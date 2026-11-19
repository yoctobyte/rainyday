---
id: 0030
type: hardening
area: arch
prio: 70
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: The defences that turn bugs into crashes instead of root: none of them is on today.
---

# 0030 Hardening: SMEP, SMAP, mmap_min_addr, stack protector, IST

Audit "hardening that is missing".

- **SMEP** (CR4 bit 20) when the CPU has it: the kernel never executes
  user pages. Independent of everything else: do first.
- **SMAP** (CR4 bit 21), once every user access goes through 0024's
  helpers (`stac`/`clac`).
- **mmap_min_addr**: no mapping below 64 KiB (`MAP_FIXED`, ELF segments),
  so a kernel null dereference is a fault, not attacker data.
- **Stack protector** in the gcc build (`-fstack-protector-strong`, a
  per-boot canary); in pxx when it has one (file it there).
- **IST stacks** for NMI, #DF, #MC (`arch/x86_64/cpu.c:95`).
- Kernel pointers out of logs and /proc (with 0026).

Done when: each on, with a test that shows it working (a deliberate kernel jump to a user page faults under SMEP; mmap at 0 fails; a deliberate stack smash in a debug build is caught), regression green on gcc and pxx.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-19: 2026-11-19: SMEP and SMAP on where the CPU has them (cpu.c cpu_protect, CPUID 7 EBX bits 7, 20; every CPU; nosmep, nosmap on the command line). trap_common clears AC (clac, when SMAP is on): an interrupt or exception does not, and a program may set it; SYSCALL already masks AC (MSR_FMASK). A SMAP refusal on a present page used to be 'mapped' again and again by uvm_fault: stray_user_access stops that. Test: user/smaptest with selftest.probe=1 (/proc/sys/debug/probe, root, absent otherwise): the kernel reads a user address, reads one with AC set by the program, and calls one (only with SMEP on); each kills the writer. This Xeon (Ivy Bridge) has SMEP but no SMAP: SMAP is checked under QEMU TCG -cpu max. Left in 0030: mmap_min_addr, the stack protector, IST stacks, kernel pointers out of logs.

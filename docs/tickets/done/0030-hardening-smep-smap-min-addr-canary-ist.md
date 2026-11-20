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
- 2026-11-20: 2026-11-20: the rest. mmap_min_addr: nothing below 64 KiB but by CAP_SYS_RAWIO (uvm_place for MAP_FIXED, MAP_FIXED_NOREPLACE, mremap, shmat; ELF segments in elf.c): EPERM, as Linux. Stack protector in the gcc build: -fstack-protector-strong with the global guard (no per-CPU %fs), seeded before kmain from RDSEED/RDRAND and the TSC (arch/x86_64/canary.c, built without the protector), __stack_chk_fail panics; 642 functions checked. pxx has no protector yet (its probe says ENODEV). IST stacks (4 KiB per CPU) for NMI, #DF, #MC; those three panic at once, before the lock (nothing sleeps on an IST stack). The kernel log (syslog/dmesg) takes CAP_SYSLOG to read (dmesg_restrict=1): it holds kernel addresses. /proc's kernel pointers: 0026. Tests: user/hardentest (mmap_min_addr, dmesg; Linux, gcc, pxx), tools/smashtest.sh (smashtest: a deliberate kernel stack overflow panics 'stack smashed' on gcc; dftest: a deliberate double fault panics 'double fault' from its IST stack instead of a silent reset; gcc and pxx).
- 2026-11-20: 2026-11-20: kernel stacks: a magic word at each one's lowest (KSTACK_MAGIC, Linux's STACK_END_MAGIC), checked at every syscall's end and every switch away; changed, a panic naming the process (an overflow used to run silently into the FPU area and the next block). 64/64 units on gcc with it.
- 2026-11-20: 2026-11-20: the pxx build has the stack protector too (pxx latest-4fb6638f1f: SSPFLAGS in arch.mk, canary.o without); smashtest panics 'stack smashed' on gcc and pxx. pre-commit set green on the merged main (70/70 units both toolchains).
- 2026-11-20: open -> done. merged to main 2026-11-20; pre-commit set green on gcc and pxx; leftovers in 0059

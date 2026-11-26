---
id: 0051
type: umbrella
area: security
prio: 92
parent: 
blocked-by:
owner:
created: 2026-11-18
summary: Not 'no bugs': a bug in a driver, or in most of the kernel, cannot break isolation. The isolation core (mm, the gate, user access, syscall entry: ~4,000 of ~53,000 lines) checked three ways besides tests.
---

# 0051 Isolation, double and triple checked

The owner's goal (2026-11-18): a minimal kernel, double and triple
checked, with drivers in user space. That does not mean no errors; it
means proper isolation. A full proof (seL4: ~10k lines of C, ~20
person-years) is out of reach for ~53,000 lines speaking Linux's ABI;
but what isolation rests on is small, and gets more than tests:

- mm/ (regions, frames, faults): ~2,000 lines
- dev/vfio.c (the gate): ~1,000
- user access, syscall entry, seccomp, confinement: ~1,000

The four checks, from the most rigorous to the broadest:
1. 0052 contracts on the small functions, machine-checked for every input
2. 0053 a model of the gate's protocol, every interleaving explored
3. 0054 the core's invariants checked at run time in a debug build
4. 0055 fuzzing against those invariants, and against Linux

They meet 0016 (driver isolation): its bugs (0033, 0034, ...) are fixed
against the model and checked by the invariants; 0039's hostile-driver
tests become the model's and the fuzzer's adversary.

Also counts as checking: every test runs on Linux first; two compilers
(gcc, pxx) build the same kernel, and a difference is a bug in one.

Done when: the four children are done, and docs/assurance.md says what
is checked how, and what is not.

## Log

- 2026-11-18: opened.
- 2026-11-19: Owner, 2026-11-19: no formal proof wanted (that was a question); the work is tightening: the model, invariants, contracts where cheap, fuzzing. Moving subsystems to user space is an option, not the plan (performance): 0057.
- 2026-11-19: Correction (owner, 2026-11-19): ext moves to user space (the plan), the in-kernel ext kept as an option: 0057.
- 2026-11-26: open -> done. every child done: contracts (0052), the gate's model (0053), invariants (0054), fuzzing (0055), ext in user space (0057); what each covers and does not: docs/assurance.md.

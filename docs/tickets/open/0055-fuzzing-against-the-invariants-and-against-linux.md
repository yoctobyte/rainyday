---
id: 0055
type: feature
area: security
prio: 65
parent: 0051
blocked-by:
owner:
created: 2026-11-18
summary: random system calls against the invariant build, results compared with Linux where both answer, and gcc against pxx builds
---

# 0055 Fuzzing against the invariants, and against Linux

- A fuzzer: random system calls with argument shapes from a small table
  (pointers: valid, unmapped, kernel, wrapping; lengths: 0, page, huge),
  for minutes, under the invariant build (0054); a panic or a broken
  invariant is a finding, with the seed to replay it.
- Differential: the units' tests already run on Linux first; add the
  fuzzer's deterministic calls run on both, and compare results (errno
  classes, not exact values).
- Two compilers: the same fuzz seed on the gcc and the pxx kernel.

Done when: tools/fuzz.sh SEED MINUTES runs; an hour each on both kernels
finds nothing new (or its findings are tickets).

## Log

- 2026-11-18: opened.

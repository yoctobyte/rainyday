---
id: 0160
type: feature
area: proc
prio: 40
parent: 
blocked-by:
owner:
created: 2026-12-17
summary: user/rulswfuzz: random replies of every kind, contexts of random bytes, threads, interrupts, wrong tags, garbage, kills and reopens against NT children making random calls and exceptions; nothing found in the kernel
---

# 0160 A hostile NOT: /dev/rulsw fuzzed as root

Poke's robustness pass (12-17), next to 0159. NOT is trusted, but a bug in it should not hang or crash the kernel, and an NT thread must stay killable whatever NOT answers.

user/rulswfuzz.c (its header lists the moves). It checks that the kernel keeps serving requests (none for 10 s is a hang, with a sysrq-w dump) and that every child is reaped within 10 s of SIGKILL.

Two of its first results were the fuzzer's own bugs, not the kernel's. It answered an INTERRUPT's call with the thread id as the tag: three threads waited for ever. That's correct behaviour, and the debug dump of the queues showed them in `taken`. Its reopen was EBUSY while a just-forked child still held the old file (Unix semantics; it now retries).

Done when: it passes on both kernels, on 1 and 2 CPUs, with several seeds; in the quick list.

## Log

- 2026-12-17: opened.
- 2026-12-17: 3 rounds x pxx/gcc, 1 and 2 CPUs, time seeds (1797525730 ... 1797526945), 20 s each: rulswfuzz 98k-186k requests a run, privfuzz 330k-666k calls, all ok. No kernel finding. In the quick list.
- 2026-12-17: open -> done. passes; no kernel finding

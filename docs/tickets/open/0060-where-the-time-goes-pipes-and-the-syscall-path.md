---
id: 0060
type: research
area: proc
prio: 30
parent: 
blocked-by:
owner:
created: 2026-11-20
summary: pixx's first speed comparison with Linux (same userland, QEMU/KVM): pipes 9x/38x slower (gcc/pxx), a 1-byte read+write 5x/8x, fork+exec 1.6x/4x; find where the time goes before changing anything
---

# 0060 Where the time goes: pipes and the syscall path against Linux

From pixx-cc (2026-11-20), not a request: the same pixix userland on
Rainyday and Linux, QEMU/KVM, 2 CPUs, best of 2 on a busy host, Rainyday
gcc / Rainyday pxx against Linux:

| what                                  | gcc   | pxx  |
|---------------------------------------|-------|------|
| 200 MB through dd \| cat (a pipe)     | 9x    | 38x  |
| 500k 1-byte read + write              | 5x    | 8x   |
| fork + exec                           | 1.6x  | 4x   |
| 2 fork loops at once                  | 1.4x  | 5x   |
| tmpfs, 256 MB                         | 1.6x  | 2.7x |
| 2000 files created and deleted        | 1.7x  | 4x   |
| boot to a shell                       | about equal |  |

Script: /data/projects/pixx/work/bench/bench.py (result*.txt there).

The owner gives up speed for isolation gladly (0024's bounce buffer is
by choice), so this is about waste, not the design: measure first (where
a pipe's 64 KiB goes: the bounce, the pipe's own buffer and wakeups, the
big lock; what a null syscall costs and where), and the pxx factor on
top of gcc's (codegen, or something only the pxx build does). Fix only
what is waste; 0058 is the place for the copy itself.

Done when: a profile of the pipe and of a null syscall on both kernels,
the causes named in the log, and tickets for those worth fixing.

## Log

- 2026-11-20: opened.

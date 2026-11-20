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
- 2026-11-20: Measured with the new user/speedtest (best of 5 rounds; the host was at load 27) on Rainyday gcc and pxx and on Alpine's linux-lts 6.18 (tools/micetest-linux.sh UNIT=speedtest), same QEMU/KVM. The bare syscall was never the problem: getppid 0.55 us on gcc against Linux's 1.0 (its mitigations). The time went to three things, all waste, none the design: (1) mm/kmalloc.c tested #ifdef CONFIG_MMU without including config.h, so its cache of large blocks was compiled out on every profile: each read's or write's bounce buffer of 2+ pages was mapped page by page and unmapped with a TLB flush, every call (a 4 KiB read 10 us; kmalloc+kfree of 4 KiB 8,500 cycles). Fixed (it includes config.h), and make check-units now refuses a .c file with a CONFIG_ #if but no #include "config.h" of its own (kmalloc.c was the only one). (2) wakeup() scanned all 512 process slots, and a pipe wakes twice per read and per write: sleepers are now in 64 lists by a hash of their channel (proc.c: they link themselves in the three sleep functions and out when they run again, however woken; an exiting process still linked panics). (3) The pipe copied a byte at a time with a modulo (pixx's lead) into a 16 KiB ring: now at most two memcpy each way, the ring CONFIG_PIPE_SIZE (64 KiB on PC as Linux, 4 KiB on the ESP32 profile as the owner asked), and a write of up to PIPE_BUF goes in whole or waits (POSIX; it could be split before). Also x86-64 memcpy/memset are rep movsb/stosb (arch/x86_64/memcpy.S, MEM_SRCS in arch.mk; other arches keep lib/memcpy.c; memmove copies overlapping ranges itself). Results, Linux / Rainyday gcc / pxx: getppid 1037 / 551 / 2489 ns; 1-byte pipe round 3128 / 1570 (was 6200) / 7074 ns; 4 KiB read of /dev/zero 1757 / 1145 (was 10,000) / 2291 ns; 64 KiB 10.1 / 11.0 (was 50) / 10.3 us; pipe to a child, 4 KiB writes 641 / 764 (was 95) / 346 MB/s, 64 KiB 1181 / 1306 (was 93) / 694 MB/s; fork+wait 252 / 171 / 612 us; fork+exec+wait 807 / 532 / 1370 us. So gcc's Rainyday is at or past Linux on all of these; what is left is pxx's code (2-5x gcc's on the syscall path), which pixx has sent to the pxx sessions. speedtest fails where a 4 KiB read costs more than 5 bare syscalls or a pipe round more than 6 (the old kernel: 7.5-9.4 and 8-11; now about 2 and 3); it skips those checks under kmalloc.poison=1 (each reuse of a large block is checked byte by byte there), so regress.sh runs it in a plain boot as well.
- 2026-11-20: open -> done. three wastes fixed (kmalloc cache off, wakeup scan, byte-wise pipe) + rep movsb; gcc at or past Linux; pxx's codegen is the pxx sessions'
- 2026-11-20: After: pixx's bench.py (2 CPUs, load 10-15) still showed dd bs=1 at 4.6x Linux on gcc. Checked with busybox dd bs=1 count=200000 in QEMU -smp 2, both kernels, pinned to each CPU and free (a scratch ddtime.c): the same kernel gave 3 us a block in one boot and 20-28 us in another, and Linux 6.18 did the same, 2 to 43 us between boots, with the host's load at 12-19. Neither CPU placement, idle-CPU wakeups (none past 20,000) nor smp_kick (no kicks) was involved. On a quiet boot, 2 CPUs: Linux 1.9-3.7 us, Rainyday 2.5-4.6 us. So most of that gap is the host; what remains (1-1.5x at 2 CPUs; at 1 CPU Rainyday is ahead) is the big lock taken and dropped on every call. That is the design until there are finer locks. micetest-linux.sh takes QEMU_EXTRA now (-smp 2 for Linux too).
- 2026-11-20: ultrareview 1: pipe_poll said POLLOUT with one free byte while a write up to PIPE_BUF goes in whole or not (an O_NONBLOCK writer's loop spun; on ESP32 whenever the pipe was not empty): now POLLOUT needs PIPE_BUF free (Linux's free slot); selecttest checks it (failed on the old kernel). pipe() no longer zeroes its 64 KiB ring.

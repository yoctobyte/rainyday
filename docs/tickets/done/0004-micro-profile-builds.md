---
id: 0004
type: feature
area: build
prio: 50
parent:
blocked-by:
owner:
created: 2026-11-14
summary: The micro profile compiles for a 32-bit target (Xtensa or RV32), keeping the portable code 32-bit clean.
---

# 0004 The `micro` profile compiles for a 32-bit target

State: in progress (needs 0005 for the rest)

A `micro` profile (the shared core, no MMU, UART console, a RAM or small
filesystem) compiled by pxx for Xtensa (ESP32-S3) or RV32, and by gcc for
a 32-bit target as the reference. Compile and link only; booting is the
ESP32 port, later. Finds 64-bit assumptions and unaligned accesses.
pxx gaps go to a pxx session (lockstep).

Done when: the regression builds `micro` with both compilers, warnings
clean.

## First measurement (2026-11-14)

Tools on plexus: Espressif's gcc 15.2 for Xtensa (`xtensa-esp32s3-elf-gcc`)
and RISC-V (`riscv32-esp-elf-gcc`) in `~/.espressif/tools`, and
Espressif's QEMU for both (a later boot test). pxx: `--target=xtensa`
and `--target=riscv32`.

A syntax-only pass of every portable `.c` file with the ESP32-S3 gcc
(`-Wall -Wextra`, the x86 `asm/` headers standing in): no errors, 652
warnings.

- 518 casts between pointers and integers of another size: user
  addresses carried as `uint64_t` (system call arguments, `user_ok`,
  copy-in and copy-out). Linux carries them as `unsigned long`; so
  should Rainyday (pointer-sized on both).
- 130 `printf` formats (`%lu` with `uint64_t`, and the like).
- 2 shifts wider than the type.

By file: `syscall.c` 324, `fs/procfs.c` 177, `net/socket.c` 55,
`proc.c` 40, `mm.h` 32, then a long tail of under 30 each.

## Progress

- User addresses: 173 functions took a `uint64_t` parameter that they
  cast to a pointer; those parameters are now `unsigned long`
  (pointer-sized), and the 55 header prototypes follow. Done by a script
  with one rule (cast to a pointer = an address); 64-bit quantities
  (offsets, flags) stay `uint64_t`. On x86-64 the two types are the
  same, and both kernels are byte-identical to before (gcc and pxx).
- The ESP32-S3 pass is now 0 errors and 290 warnings: 177 are `printf`
  formats in `fs/procfs.c` (`%lu` with `uint64_t`: wants `%llu` once
  kprintf's `ll` is checked), most of the rest are physical addresses
  and `P2V`/`V2P` in `mm.h`, which belong to the MMU unit (0005).
- `printf` formats: Rainyday's formatter now follows C (`l` is `long`, `ll`
  is `long long`); every 64-bit value prints with `%ll…`. The kernel has
  its own `include/stdint.h`, the same on every arch as Linux's u8..u64
  are: 64 bits is `long long`, 32 bits is `int` (the ESP toolchains'
  newlib makes it `long`), pointer-sized is `long`. gcc and pxx both
  take it over their own. Both x86-64 kernels and both profiles build
  without warnings.
- The ESP32-S3 pass: 0 errors, 163 warnings, all casts between pointers
  and integers of another size: physical addresses as `uint64_t`
  (`mm.h`'s `P2V`, `dev/dma.h`, `boot.c`'s multiboot) and the trap
  frame's 64-bit registers holding user addresses (`syscall.c`,
  `proc.c`, `signal.c`, `ptrace.c`). Both belong to the port itself: a
  `phys_addr_t` per arch, and per-arch trap frames and system call entry.

## Second measurement (2026-11-16, rainyday 29ca5dd, pxx f2629553ba)

The same pass after two days of PC work (USB, rump NICs, netboot):

- ESP32-S3 gcc, syntax only, the 60 portable files: 0 errors, 155
  warnings (93 integer-to-pointer, 59 pointer-to-integer casts: the
  port's physical addresses and trap frame, as above; 3 shifts wider
  than the type). Nothing new.
- Objects (`-Os -mlongcalls`): 22 of 60 compile. The other 38 include an
  x86 `asm/` header with inline asm in it (35 of them `cpu_index`'s
  `str`); the real port brings its own `asm/` headers.
- Code size: those 22 are 0.74 of their x86-64 `-Os` size; scaled, the
  portable core is about **250 KB of Xtensa code**. Flash is not the
  problem (4-16 MB).
- RAM is: the portable files' static data is 4.6 MB. The biggest:
  `pmm refs` 2 MB and `ram` 128 KB (sized from the arch's
  `DIRECT_MAP_SIZE`, so a port's own layout.h shrinks them), `procs`
  603 KB (`NPROC` 128 x a 4.8 KB `struct proc`), virtio's buffers
  1.4 MB (not a micro unit), `ns recs` 72 KB (4 x NPROC), `log_buf`
  64 KB. Against the S3's 512 KB SRAM (8 MB with PSRAM), `NPROC` and
  `LOG_SIZE` need to be profile values, which the profile mechanism
  (units on/off only) cannot say yet.
- pxx `--target=xtensa --freestanding`: 9 of 60 compile. The rest stop
  at the x86 inline asm; 13 of those only have it in unused `static
  inline` functions, which gcc drops (pxx gap g20 in docs/rump-pxx).
  Where both compile, pxx's objects are 8-15x gcc's: each carries an
  ESP-IDF application runtime (`app_main`, `PXXIdfStdWrite`, atexit,
  `PXXNilRef`; about 7 KB, against 1.4 KB for an x86-64 freestanding
  object), and the code is larger (`memset` 1.3 KB). Both are pxx work.

## Log

- 2026-11-18: moved into the ticket folders (status was the State line above).
- 2026-11-26: done: the 32-bit no-MMU profile is esp32s3 (Xtensa LX7; the ticket's micro), and it builds with gcc and pxx, no warnings (2026-11-26); regress's profiles section builds it on both and fails on a warning. RV32 is not a profile yet: it comes with a board.
- 2026-11-26: open -> done.

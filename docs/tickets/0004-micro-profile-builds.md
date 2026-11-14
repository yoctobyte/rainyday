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
  should Gibux (pointer-sized on both).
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
- `printf` formats: Gibux's formatter now follows C (`l` is `long`, `ll`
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

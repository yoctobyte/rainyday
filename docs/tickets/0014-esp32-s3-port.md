# 0014 The ESP32-S3 port

State: open

Gibux boots on an ESP32-S3: first in Espressif's QEMU, later on a board.
This is the `micro` row of `docs/design.md` made real: the shared core,
no MMU, a UART console, programs that run from flash.

Done when: an ESP32-S3 in QEMU boots Gibux to a shell on the serial
console, runs a program from flash, and the regression boots it with gcc
and with pxx.

## Decisions (2026-11-17, with the user)

- **ESP-IDF is linked, not reverse engineered.** Its open parts
  (Apache-2.0) are used for what they are good at: the 2nd-stage
  bootloader, the ROM's linker scripts, the register-level HAL. FreeRTOS
  is not used. Gibux is the operating system.
- **Wi-Fi comes last** and needs the closed radio blobs. Whether
  Gibux images may carry them is the user's decision, to be made when we
  get there. The blobs reach the OS through one callback table
  (`wifi_osi_funcs_t`), which Gibux would provide.
- **QEMU only** until the user attaches a test board. The ESP32s already
  on plexus run the user's software and are not touched.
- **Work split:** this session the kernel; pxx's needs go to the pxx
  sessions (lockstep: no workarounds in Gibux); pxx2 researches the boot
  recipe and the cache MMU numbers.

## Stages

1. **Boot.** `arch/xtensa`, profile `esp32s3`. The stock IDF bootloader
   loads Gibux as an app image. UART console, `kprintf`, `panic`, the
   exception and interrupt vectors (the windowed ABI's spill vectors
   among them), a timer tick. Milestone: "Hello from Gibux." and a
   running clock.
2. **Memory and processes.** `mm/nommu` (0005), the page allocator over
   internal SRAM (and PSRAM when there), `NPROC` in single digits,
   context switch with the register windows spilled.
3. **Programs from flash (XIP).** Code and constants stay in flash,
   mapped by the cache MMU; only data, heap and stack are in RAM. How
   several instances of one program share their code is chosen from a
   measurement: remapping the MMU per task switch, or pxx code that
   reaches its globals through a base register (THREADPTR). Linux's
   Xtensa system call numbers and register conventions as the ABI.
4. **A shell on the serial port.** initramfs from a flash partition,
   ramfs, a pxx-built shell.
5. **Network in QEMU** through its emulated Ethernet (openeth).
6. **Wi-Fi on a board** (the blobs; see above).

## Progress

- `NPROC` and `LOG_SIZE` are profile values: a profile's `.mk` may set
  `CONFIG_NPROC` and `CONFIG_LOG_SIZE` (numbers; the Makefile gives the
  PC's defaults, 128 and 64 KiB), and `config.h` carries them. The `pc`
  kernel's code is unchanged.

---
id: 0014
type: feature
area: esp32
prio: 50
parent:
blocked-by:
owner:
created: 2026-11-17
summary: Rainyday on the ESP32-S3: no MMU, UART console, programs from flash; QEMU and the test board.
---

# 0014 The ESP32-S3 port

State: in progress (stages 1-2 done; the first program runs in QEMU)

Rainyday boots on an ESP32-S3: first in Espressif's QEMU, later on a board.
This is the `micro` row of `docs/design.md` made real: the shared core,
no MMU, a UART console, programs that run from flash.

Done when: an ESP32-S3 in QEMU boots Rainyday to a shell on the serial
console, runs a program from flash, and the regression boots it with gcc
and with pxx.

## Decisions (2026-11-17, with the user)

- **ESP-IDF is linked, not reverse engineered.** Its open parts
  (Apache-2.0) are used for what they are good at: the 2nd-stage
  bootloader, the ROM's linker scripts, the register-level HAL. FreeRTOS
  is not used. Rainyday is the operating system.
- **Wi-Fi comes last** and needs the closed radio blobs. Whether
  Rainyday images may carry them is the user's decision, to be made when we
  get there. The blobs reach the OS through one callback table
  (`wifi_osi_funcs_t`), which Rainyday would provide.
- **QEMU only** until the user attaches a test board. The ESP32s already
  on plexus run the user's software and are not touched.
- **Work split:** this session the kernel; pxx's needs go to the pxx
  sessions (lockstep: no workarounds in Rainyday); pxx2 researches the boot
  recipe and the cache MMU numbers.

## The boards

**The test board** (attached to plexus 2026-11-17): an ESP32-S3R8,
revision v0.2, 8 MB **octal** PSRAM in the package, 16 MB quad flash, on a
WCH CH343 USB-UART at
`/dev/serial/by-id/usb-1a86_USB_Single_Serial_5A84004381-if00` (not the
chip's own USB-Serial-JTAG). With octal PSRAM, GPIO 33..37 belong to the
PSRAM bus. The partition table of the QEMU recipe (factory app, 1 MB at
0x10000) fits it. Only this board is ever opened; the other ESP32s on
plexus run the user's software.

The user's other S3 boards are ESP32-S3 SuperMinis (S3FH4R2): 4 MB flash and
2 MB quad PSRAM in the package (PSRAM CLK on GPIO 30, CS on 26, 40 MHz in
the user's own ESP-IDF projects). **Rainyday finds the PSRAM itself and uses
it when it is there, and boots without it when it is not** (the user's
request, 2026-11-17): the S3 cannot tell quad from octal (ESP-IDF chooses at
build time), so one image tries octal, then quad, reading the chip's ID
and size each time; neither answering means internal SRAM only. PSRAM pages are
cache MMU entries (bit 15); they hold program data, the page cache and
buffers, never DMA buffers or what the flash-write path touches (PSRAM
shares the cache with flash). The D-cache is write-back: written back
before a remap or a DMA.

## Stages

1. **Boot.** `arch/xtensa`, profile `esp32s3`. The stock IDF bootloader
   loads Rainyday as an app image. UART console, `kprintf`, `panic`, the
   exception and interrupt vectors (the windowed ABI's spill vectors
   among them), a timer tick. Milestone: "Hello from Rainyday." and a
   running clock.
2. **Memory and processes.** `mm/nommu` (0005), the page allocator over
   internal SRAM and, when it is found, PSRAM (above), `NPROC` in single digits,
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

### Stage 1: boot (2026-11-17)

`make TOOLCHAIN=gcc PROFILE=esp32s3 INITRAMFS=root.cpio`, then
`tools/esp32run.sh kernel/build/gcc-esp32s3/rainyday.elf` boots it in
Espressif's QEMU through the stock ESP-IDF v6.0.1 bootloader (its binaries
in `~/rainyday-payload/esp32/idf-v6.0.1`; pxx2's recipe and the chip facts in
`~/rainyday-payload/esp32/README.md`). The kernel runs all of `kmain`:

    Hello from Rainyday.
    rainyday: 200 KiB free
    rainyday: initramfs: 1 files, 4 KiB
    rainyday: 156 KiB free after the initramfs
    rainyday: init: /init: cannot execute (error 8)

which is where it must stop until programs can be loaded (stage 3).

What it took, besides `arch/xtensa`:

- **The portable core lost its x86-64 parts**, each now the arch's:
  - the system call numbers are names (`asm/unistd.h`, `__NR_read`; the
    Xtensa table is Linux's, with the calls it lacks numbered past 32 bits
    so they never match);
  - the trap frame is read through `tf_nr`, `tf_arg`, `tf_ret`, `tf_sp`
    and friends (`asm/trap.h`);
  - a thread's FPU and TLS state is `struct thread_arch` with hooks
    (`asm/thread.h`), and a new thread's first context is
    `arch_initial_ctx`;
  - the signal frame and `rt_sigreturn` are `arch/<arch>/signal.c`;
  - the multiboot reader is `arch/x86_64/multiboot.c`; `arch_prctl` is
    x86's own (`arch_dispatch`).
  The PC kernel's code was byte-identical through the renaming, and
  regression-checked after the moves.
- **The build is per arch:** `arch/<arch>/arch.mk` lists the arch's files
  and how each toolchain compiles and links; the Makefile keeps the
  portable list. New units: `MMU` (paging, `mm/uvm.c`, `vmalloc`, the ELF
  loader) and `PTRACE`; without `MMU`, `mm/nommu.c` (ticket 0005). The
  access rule that `/proc`, `process_vm_*` and ptrace share moved to
  `procvm.c`.
- **Sizes per profile:** besides `NPROC` and `LOG_SIZE`, the terminal
  rings, POSIX timers, the block cache's hash, and the network's loop and
  ARP queues. The S3's kernel .bss went from 204 KB to 119 KB.
- **The page allocator** manages `RAM_BASE..RAM_BASE+RAM_SIZE` (the PC: 0
  and the direct map; the S3: its internal SRAM at 0x3FC88000).
- **The image** (`arch/xtensa/esp32s3.ld`): vectors and entry code in
  IRAM, data and .bss in DRAM, the kernel's code executed in place from
  flash (IROM, 217 KB), constants and the built-in initramfs in flash too
  (DROM). The app descriptor the bootloader checks is `start.c`'s.
- **Entry and interrupts** (`vectors.S`, `entry.S`): the six window
  handlers; one entry for exceptions and level-1 interrupts that builds a
  trap frame 16 bytes below the interrupted stack and calls `trap()`
  through a trampoline whose ENTRY owns the frame, so spills of older
  frames still find their stacks; `swtch` spills the register file with a
  chain of call12s; `fork_trampoline` and `trap_return`. The timer tick
  (CCOMPARE0) runs through all of it (105 ticks in a test); a kernel fault
  prints the frame and panics.
- **Devices:** UART0 as the console (receive through the interrupt
  matrix), the system timer as the clock (16 MHz), the hardware RNG.

Not yet tested, because nothing runs them before init: `swtch`,
`fork_trampoline`, `trap_return` (stage 2's kernel threads and stage 3's
programs will).

Found on the way, fixed for every arch: `sysfs`'s `gen_file` read an
uninitialised pointer when a file could not be created (out of memory).

### On silicon (2026-11-17)

pxx2 flashed stage 1 to the test board (the user's OK): the same output
as QEMU, the watchdogs stay off. Silicon needs the ROM's cache mode set
before the first fetch from flash (QEMU does not model it):
`xtensa_start` and the cache set-up run from IRAM.

### The first program (2026-11-17)

`tools/esp32-hello.sh` boots with `tests/xtensa/hello.c` as init:

    rainyday: starting /init (pid 1)
    hello from a program
    rainyday: pid 1 exited with status 0

So the scheduler, `swtch`, `fork_trampoline`, `trap_return`, user mode,
system calls by Linux's Xtensa convention, the tick in user mode and exit
all work. `mm/nommu_exec.c` loads a 32-bit position-independent ELF
(gcc `-fPIE -pie`, no dynamic linker, relative relocations only) into one
block of RAM and builds Linux's initial stack in 32-bit words; a process's
blocks are freed with it. The first bug: a frame that calls with call12
needs 48 bytes (`entry a1, 48`), 16 plus the 32-byte area its overflow
fills; `swtch` and `spill_chain` had less.

Next: the program's code in place in flash (XIP), vfork, mmap without an
MMU (malloc), the Xtensa signal frame, and a pxx-built program.

### vfork, the kernel stack, PSRAM (2026-11-17)

- A trap from a program builds its frame at the thread's kernel stack
  (`user_entry`), after spilling the program's older register windows to
  its own stack. vfork (clone with `CLONE_VM | CLONE_VFORK`, Xtensa's
  argument order) passes `tests/xtensa/vfork.c` in QEMU and on silicon.
- `/sys` is a unit (`CONFIG_SYSFS`), off here: its tree took 84 of the
  160 KB left.
- PSRAM (`arch/xtensa/psram.c`): mapped at the top of the cache MMU,
  measured by a fault-tolerant probe; program images go there and their
  code runs from it (written back from the D-cache, invalidated in the
  I-cache). Without PSRAM, SRAM as before. Missing: the MSPI set-up for
  the chip (octal on the test board), from ESP-IDF's `esp_psram`.
- BusyBox for the S3 (pxx2's measurement, `~/rainyday-payload/esp32/busybox`):
  hush and 35 applets, 78 KB of code, all relocations relative; 1,183 of
  1,296 are in the code segment, so a shared text needs each instance's
  data at one address (remap per switch) or base-register addressing in
  pxx. Undecided; meanwhile each instance's code is a copy in PSRAM.
- The pxx build of `arch/xtensa`: struct zeroing and copying in
  freestanding Xtensa objects are missing in pxx (reported); the assembly
  goes through the Xtensa toolchain's assembler.

### Octal PSRAM, mmap, signals (2026-11-17, later)

- Octal PSRAM set-up (`octal_init`, after ESP-IDF's `esp_psram_impl_octal.c`
  and pxx2's board test): the test board's chip reports AP Memory, 8 MiB;
  all 8 MiB mapped. On silicon the vfork test's code runs from PSRAM
  (0x438xxxxx). Quad PSRAM (the SuperMini's) is not done.
- mmap without an MMU (`uvm_place`, `uvm_populate`, `uvm_grow` in
  `mm/nommu.c`; the MMU's versions in `mm/uvm.c`): anonymous memory is a
  real block, PSRAM first; MAP_FIXED is EINVAL; brk and mremap never grow
  in place, mremap moves (a copy); a file mapping is copied in. `mmap2`;
  the mmap flags are the arch's (`asm/mman.h`; Xtensa's MIPS-like
  MAP_ANONYMOUS 0x800). `tests/xtensa/mmap.c`: QEMU and silicon.
- Signals (`arch/xtensa/signal.c`): Linux's Xtensa frame; the handler is
  entered as if by call4 (a4 return address, a6..a8 arguments, a1 the
  frame); without SA_RESTORER it returns through the kernel's
  `sigreturn_tramp`. 32-bit programs (`USER_ILP32`) get sigaction,
  siginfo and stack_t in their layout. `tests/xtensa/signal.c`: QEMU and silicon.
- The pxx build links (pxx latest-5c3269f5f6): .bss 129 KB (gcc 120), code
  1.18 MB (gcc 275 KB), over the stock 1 MB app partition;
  `~/rainyday-payload/esp32/partitions-big` (0x1F0000) holds it, and
  `tools/esp32run.sh` takes it as ESP_PARTS. With pxx latest-ad4a245a55
  (function alignment in .iram1.text, and the struct result pointer for
  an external callee, both fixed) it boots in QEMU and passes
  `tests/xtensa/vfork.c`, `mmap.c` and `signal.c`, with PSRAM and
  without. Not on silicon yet: the board's partition table is 1 MB. A new
  pxx needs a clean build (the objects do not depend on the compiler). The code size
  gap is pxx's Xtensa code density (every value in a stack slot); a
  register allocator for Xtensa is the owner's decision.
- 32-bit programs (`uabi.h`, for pxx crtl's Xtensa table): the time64
  calls go to the 64-bit timespec handlers; iovec, rusage, sysinfo,
  pselect6's mask argument and epoll_event (16 bytes) in the program's
  layout; lseek/truncate offsets sign-extended. The time32 calls (pxx's
  crtl makes them: clock_gettime 245, nanosleep, utimensat, ppoll), the
  timeval and itimer calls, times and get/setrlimit are translated as
  Linux's compat layer does (each structure widened into a copy below the
  program's stack pointer, the 64-bit handler run on it, the result
  narrowed back). 64-bit offsets in register pairs (pread64, pwrite64,
  truncate64, ftruncate64, fallocate, fadvise64_64, readahead,
  sync_file_range2) as Linux/Xtensa has them, measured with
  `qemu-xtensa -strace`. Still ENOSYS: the old stat family and statfs
  (crtl uses statx), sendmsg/recvmsg, adjtimex, the time32 mq/sem/recvmmsg
  timeouts. `tests/xtensa/abi32.c`: QEMU (gcc and pxx kernels) and
  silicon. Open: crtl's vfork.

### Toward the shell (2026-11-17, evening)

- The owner: the test board may be repartitioned (pxx2 flashes
  `partitions-big`), and the shell goes ahead (BusyBox NOMMU + hush, pxx
  side by pxx2 and frank-user).
- Pages from PSRAM (`mm/pmm.c`, `ARCH_BULK_MEMORY`): once SRAM is down to
  `BULK_SRAM_RESERVE` pages, `frame_alloc` takes PSRAM pages; their users
  counts live in PSRAM. File data (the initramfs, ramfs) fits now.
- The tty and file ioctls' numbers per arch (`asm/ioctls.h`): Xtensa's
  are mostly `_IOR`/`_IOW`-encoded (TIOCGWINSZ 0x80087468).
- execve's argv/envp in the program's word size; `tests/xtensa/vforkexec.c`
  (vfork, exec, wait: a shell's way without an MMU) passes in QEMU.
  `tools/esp32-exec.sh NAME=FILE...`: an initramfs of several programs.
- pxx programs for Rainyday/S3: frank-user's ld route (`--no-ro-data`, ld
  with `tests/xtensa/prog.ld`) gives a correct PIE; the first one waits on
  a pxx fix (a pointer at an unaligned .data offset) and a crt0.
- On silicon (pxx2, test board with `partitions-big`): the pxx-built
  kernel (6c80077, pxx latest-29c8ec11bb) boots, maps the 8 MiB of octal
  PSRAM and passes `abi32.c`: 480 ms from start to halt against gcc's
  39 ms (the stack-slot code; a register allocator is asked of pxx).
  `vforkexec.c` passes with the gcc kernel (stage 3i).

## Log

- 2026-11-18: moved into the ticket folders (status was the State line above).
- 2026-11-26: time32 calls, rlimit/tms and loff_t pairs (3d1593f): abi32 passes on both S3 kernels (gcc and pxx) in QEMU. Found: a program's first sleep after boot wakes late, 581 ms for 30 (gcc kernel), 1056 ms (pxx): it scales with the kernel's code speed, so CPU work the kernel does when init first blocks (a kernel thread not yielding?); the second sleep is 40 ms. To look into.
- 2026-11-27: The late first sleep found and fixed: the system timer runs from reset, and before clock_init set the origin (boot_count) something already read the clock (the kernel lock's tick catch-up, a timestamp), so ticks reached ~70 (700 ms: the bootloader's time and early boot, hence scaling with code speed) and stayed there while the clock started again from 0: the first sleep waited the difference out. clock_ns now sets the origin on first use. abi32 checks both sleeps (< 200 ms): 54/44 ms (gcc), 59/41 ms (pxx); hello boots.
- 2026-11-27: regress boots the S3 (gcc and pxx kernels): tools/esp32test.sh runs each tests/xtensa program as /init of its own QEMU boot (abi32, mmap, signal, vfork, alloca, selfexe, vforkexec, romfile, fixed), all 9 pass on both; esp32run.sh UNTIL= stops at the halt (a boot is seconds, not the timeout); esp32-exec.sh takes TOOLCHAIN/PXX. Left for done: the shell (BusyBox NOMMU + hush, pxx side) in regress.
- 2026-11-27: The shell: BusyBox 1.36.1 hush (NOMMU, built by pxx at 6ee4a858b8, kept as ~/rainyday-payload/esp32/busybox/busybox-hush-6ee4) runs on today's kernels: tests/xtensa/shell.c runs a script by sh -c (arithmetic, a loop, $(...), a three-program pipeline, $?, uname), in esp32test (16 MB flash, QEMU only), 10/10 on gcc and pxx. Interactive on the serial console (init=/sh, typed lines: echo, ls | wc, exit 0) works too (by hand). Done-when met: a shell on the serial console, programs from flash (fixed.c runs its code in place), regress boots both kernels. Network (stage 5) and Wi-Fi (6) moved to 0068.
- 2026-11-27: open -> done. shell, programs from flash, regress boots gcc and pxx; network and Wi-Fi in 0068
- 2026-11-29: A user stack overrun corrupted the kernel silently: esp32test's shell panicked in kfree (corrupt block header) since b46f4b4 (three more /proc/<pid> files: an inode now lay where the overrun lands; before, something else took the damage unseen). A QEMU watchpoint on the block's header showed busybox's glob (walk, 4.4 KiB frame, under glob's 4.2 KiB: PATH_MAX buffers) writing 2.5 KiB below hush's 8 KiB stack into the slab page under it. Fixed: the stack is the size PT_GNU_STACK asks (Linux FDPIC's rule), else USER_STACK_SIZE, now 32 KiB (FDPIC's default 128 KiB is too much SRAM); SRAM when a run is free, else PSRAM; its lowest 16 words a pattern that each system call checks (ustack_check, mm/nommu.c): a change is SIGSEGV and a line saying so, as a guard page's fault would be, though late (the writes happened). tests/xtensa/stackguard.c in esp32test; fixed.c's no-copy limit 200 -> 240 KiB for the bigger stack. esp32run.sh: UNTIL= runs whose QEMU had already exited ended with status 1 and no output (kill under set -e). Open: the S3's Assist Debug SP monitor could make it a fault at the write (ESP-IDF's hardware stack guard); QEMU likely lacks it, the board would show.

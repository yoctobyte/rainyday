# Gibux design (draft, 2026-11-12)

## Goals

1. A small kernel in **C**, compiled by **pxx**, with a pxx-built userland
   (busybox, pxx itself) on top. Everything in the system comes out of one
   compiler that compiles itself.
2. **One source tree, two kinds of machine:** an x86-64 PC (QEMU first) and an
   ESP32 (S3 Xtensa, later the RISC-V parts). pxx already targets x86-64,
   Xtensa and RV32.
3. **Linux ABI subset** as the user contract, so stock busybox and pxx's own
   output run unmodified. Only the syscalls real programs use.
4. Small and readable over complete. xv6-sized, not Ginux-sized.

Non-goals for now: SMP, ACPI, glibc programs, systemd, containers/domains,
security hardening beyond process isolation on the PC.

## Architecture

- **Portable core:** processes, scheduler, VFS, syscall layer, ELF loader,
  pipes, console. Written **no-MMU-first**: it never depends on `fork` or on
  separate address spaces; the PC gets those as extras.
- **Arch layer per target:**
  - `arch/x86_64`: boot (UEFI or multiboot, TBD), paging, interrupts, syscall
    entry, timer, serial.
  - `arch/esp32`: ESP boot ROM entry, flat memory (SRAM + PSRAM), interrupts,
    timer, UART, `vfork`-style processes, relocatable programs.
- **Programs:** static ELF at a fixed address on the PC; relocatable (PIE or an
  FDPIC-like format) on the ESP32. busybox has a no-MMU build mode for this.

## Tiers (estimates, new C code)

| Tier | Can do | Size |
|---|---|---|
| Minimal | boot, serial console, RAM fs, static ELF, processes, ~60 syscalls; busybox `sh`; pxx self-host on the PC | ~10–15k lines |
| Usable | + net driver and TCP/IP (own or lwIP), sockets, `select`/`poll`, PTYs, disk + simple fs; dropbear, ssh in | ~25–35k |
| Full | + SMP, ACPI, threads/futex, full signals, shared mmap, /proc, /sys | ~70–100k |
| Desktop | + framebuffer, input, a small Wayland-subset compositor (mostly userspace) | +5–10k |

For comparison, Ginux `bootable-kernel-final`: ~118k lines of kernel Rust
(the syscall layer alone, `cpu.rs`, is 44.6k), ~51k boot (mostly generated),
~25k platform (OCI, domains, desktop).

## Using Ginux

Ginux is a reference, not a source to translate. Per subsystem, an agent
builds our version for our design and reads Ginux's for the Linux rules it
learned (ELF/auxv/stack layout, syscall semantics, errno values). Mechanical
extraction where it is honest: syscall numbers, constants, struct layouts.
Ginux's `docs/LINUX-COMPATIBILITY.md` is effectively a spec of what matters.
Apache-2.0: credit it in NOTICE wherever code or tables are derived from it.

## Acceptance, per rung

Real programs, not code review:

1. **Freestanding hello:** a pxx-built image that boots in QEMU x86-64 and
   prints over serial. The same on an ESP32. Shows what pxx lacks for kernel
   code (entry point, no libc, assembly stubs, boot format).
2. Paging + one user process: a pxx-built static hello via syscalls.
3. RAM fs + enough syscalls for busybox `sh`.
4. pxx compiles itself on Gibux, byte-identical to the host.
5. Networking; then dropbear (itself a pxx ticket: build dropbear with pxx).

## Open questions

- Boot route on the PC: UEFI PE (pxx has no PE writer) vs multiboot via QEMU
  `-kernel`/GRUB (ELF, which pxx writes).
- How pxx emits the few instructions C cannot express (`lgdt`, `iretq`,
  `wrmsr`, `sysret`): inline asm in pxx's C frontend, or a tiny assembler stub.
- ESP32 Wi-Fi needs Espressif's binary blob; Ethernet or no network may be
  the honest first answer there.

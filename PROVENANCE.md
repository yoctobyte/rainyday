# Provenance

Where Rainyday's code comes from, and the rules that keep it clean. Rainyday is
MIT (see `LICENSE` and `NOTICE`; Apache-2.0 until 2026-11-17).

## History

- **Gibix, 2026-11-02 to 11-12.** The prototype: pxx-built programs on the
  Ginux kernel (our fork of tag `bootable-kernel-final`, Apache-2.0, kept
  in its own repository, `gibix-kernel`). Ginux's source was read during
  this phase, to run things on it and to find its gaps. The parts read in
  detail were its socket calls (`bind`, `listen`, `accept`), `select` and
  `poll`, PTY handling, and its build and boot scripts.
- **Rainyday, from 2026-11-12 21:09 (CET).** A new kernel written from
  scratch in C, rung by rung (multiboot to long mode and a serial hello,
  then user mode, processes, files, and so on to booting Alpine Linux).
  The git history shows that growth commit by commit. The session record
  of the agent that wrote it shows no Ginux source file opened after the
  repository began.
- **Not clean-room.** The same agent that read Ginux during the prototype
  wrote Rainyday, so knowledge of Ginux could carry over. Rainyday is an
  independent implementation of Linux's behaviour, not a translation of
  Ginux's code; the two also differ in structure (Ginux keeps most of its
  system calls in one large Rust file; Rainyday is split by subsystem).

## How behaviour is decided

Linux is the reference, not Ginux. Each feature comes with a test program
in `user/` that is run on real Linux first, and then on both Rainyday kernels
(built by gcc and by pxx). Where Ginux and Linux differ, Rainyday follows
Linux. Linux's interfaces (system call numbers, structure layouts, error
values, flags) are facts of the ABI that programs depend on, and are used
as such.

## Rules

1. **No translation.** Code is not ported or translated from Ginux, Linux
   or any other project unless its licence allows it and it is marked
   (rule 3).
2. **Clean room when a reference must be read.** If another
   implementation's source has to be studied again, one agent (or person)
   reads it and writes a description of the behaviour only; a different
   one, who has not seen that source, writes the code from the
   description and from tests against Linux. Both keep their records.
3. **Third-party code stays separate.** Code from other projects (drivers,
   filesystems) lives in its own directory with its own licence file,
   preferably under a permissive licence (BSD, ISC, MIT). GPL code is
   kept out of the kernel, and out of the repository but for a few files
   listed in `NOTICE` (a Linux selftest, the virtio bus of a driver
   process, patches to GPL programs); the rest an installer fetches or
   builds on the user's machine, with the user's agreement.
4. **Credit.** Anything derived from Ginux is marked where it appears and
   in `NOTICE`.

## Images and the installer

A live or installer image may carry, each under its own licence:

| What | On the image | Condition |
| --- | --- | --- |
| the Rainyday kernel (MIT; one ESP32 part Apache-2.0) | yes | `LICENSE` and `NOTICE` on it |
| drivers and filesystems under BSD, ISC or MIT, built in | yes | their copyright notices kept |
| GPL userland (BusyBox, Alpine packages) | yes, as separate programs | their source next to the image |
| GPLv2 kernel code (a Linux driver) as **source** | yes, in its own directory with its licence | see below |
| a GPLv2 driver **built as its own userland process** (drmhost-*: Linux DRM drivers) | no, since 2026-12-22: its source only | built on the machine, see below |
| GPLv2 kernel code **built** into or for the kernel | **never** | a distributed kernel with it would be GPLv2 as a whole, not MIT (and the ESP32's Apache-2.0 part does not combine with GPLv2 at all) |

GPLv2 drivers run as userland processes of their own (drmhost-*), never
in the kernel. An image handed to others carries them as source only, and
they are **built on site** (the owner's decision, 2026-12-22): pxx builds
the driver on that machine, after its user's yes, from source on the image
or fetched over the network, the way DKMS builds ZFS on Debian.

This is a choice, not something the licences ask: a drmhost is a separate
program, and its binary may be shipped with its complete source beside it,
as distributions ship gcc. From 2026-12-07 to 2026-12-22 that was the
second way allowed here (ticket 0088). `tools/mklive.sh` now leaves the
binaries out; `GPU_BINARIES=1` still puts them in, with their source, for
the project's own test machines.

What never happens is GPLv2 code built into or for the kernel itself (the
row above). The glue that lets such drivers run is our own code or
BSD-licensed (FreeBSD's LinuxKPI), never copied from Linux, so it does not
become GPL itself.

## Licence

Rainyday is MIT since 2026-11-17 (the owner's decision); it was Apache-2.0
before. The move was possible because every contributor grants
relicensing (see `CONTRIBUTING.md`). No Rainyday code is derived from Ginux
(nothing is marked so), so Ginux's licence did not bind the choice. The
credit to Ginux stays in `NOTICE`.

Parts of others' code keep their own licence where they are, marked in
the file and listed in `NOTICE`; in the kernel only ESP-IDF's (Apache-2.0),
in the ESP32-S3 build.

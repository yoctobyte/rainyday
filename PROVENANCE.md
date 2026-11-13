# Provenance

Where Gibux's code comes from, and the rules that keep it clean. Gibux is
Apache-2.0 (see `LICENSE` and `NOTICE`).

## History

- **Gibix, 2026-11-02 to 11-12.** The prototype: pxx-built programs on the
  Ginux kernel (our fork of tag `bootable-kernel-final`, Apache-2.0, kept
  in its own repository, `gibix-kernel`). Ginux's source was read during
  this phase, to run things on it and to find its gaps. The parts read in
  detail were its socket calls (`bind`, `listen`, `accept`), `select` and
  `poll`, PTY handling, and its build and boot scripts.
- **Gibux, from 2026-11-12 21:09 (CET).** A new kernel written from
  scratch in C, rung by rung (multiboot to long mode and a serial hello,
  then user mode, processes, files, and so on to booting Alpine Linux).
  The git history shows that growth commit by commit. The session record
  of the agent that wrote it shows no Ginux source file opened after the
  repository began.
- **Not clean-room.** The same agent that read Ginux during the prototype
  wrote Gibux, so knowledge of Ginux could carry over. Gibux is an
  independent implementation of Linux's behaviour, not a translation of
  Ginux's code; the two also differ in structure (Ginux keeps most of its
  system calls in one large Rust file; Gibux is split by subsystem).

## How behaviour is decided

Linux is the reference, not Ginux. Each feature comes with a test program
in `user/` that is run on real Linux first, and then on both Gibux kernels
(built by gcc and by pxx). Where Ginux and Linux differ, Gibux follows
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
   kept out of the repository; an installer fetches or builds it on the
   user's machine, with the user's agreement.
4. **Credit.** Anything derived from Ginux is marked where it appears and
   in `NOTICE`.

## Images and the installer

A live or installer image may carry, each under its own licence:

| What | On the image | Condition |
| --- | --- | --- |
| the Gibux kernel (Apache-2.0) | yes | `LICENSE` and `NOTICE` on it |
| drivers and filesystems under BSD, ISC or MIT, built in | yes | their copyright notices kept |
| GPL userland (BusyBox, Alpine packages) | yes, as separate programs | their source next to the image |
| GPLv2 kernel code (a Linux driver) as **source** | yes, in its own directory with its licence | built only on the user's machine, see below |
| GPLv2 kernel code **built** into or for the kernel | **never** | Apache-2.0 and GPLv2 do not combine in a distributed binary |

GPLv2 drivers follow the DKMS route (as Debian ships ZFS): the image holds
their source, the installer asks the user, and pxx builds the driver on
that machine. The built result is never distributed: not on an image, not
for download, not shared between machines. The glue that lets such
drivers run is our own code or BSD-licensed (FreeBSD's LinuxKPI), never
copied from Linux, so it does not become GPL itself.

## Licence

Gibux is Apache-2.0 now. A later move to MIT is possible because every
contributor grants relicensing (see `CONTRIBUTING.md`); before such a move
the Ginux maintainers would be asked whether they object.

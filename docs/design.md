# Rainyday design

First drafted 2026-11-12; the structure below (profiles, units, drivers)
was settled with the owner on 2026-11-14. Work items are in
`docs/tickets/`.

## Goals

1. A small kernel in **C**, compiled by **pxx**, with a pxx-built userland
   on top. gcc is the reference compiler: every C source builds with both.
2. **One source tree for very different machines:** x86-64 PCs and virtual
   machines first; later boards with an MMU (aarch64, riscv64, MIPS
   routers) and microcontrollers without one (ESP32: S3 Xtensa, then the
   RISC-V parts). pxx targets x86-64, Xtensa and RV32 today.
3. **Linux ABI** as the user contract, so stock programs (busybox, Alpine,
   pxx's own output) run unmodified. The ABI is a tool, not the goal.
4. **Security matters:** Rainyday is meant for unattended network devices
   as much as for study. Drivers that need not be in the kernel should not
   be (below).
5. Small and readable over complete.

## One tree, profiles and units

The dividing line between machines is the **MMU**, not "PC versus micro".
Boards and routers with an MMU are PC-class to a kernel (paging, real
processes, the full ABI); they differ in how they find their hardware (a
device tree instead of ACPI and PCI). Only microcontrollers lack an MMU.
So there are two axes: the architecture, and MMU or not.

**Units.** An optional subsystem is a whole unit: one or more `.c` files,
chosen or left out by the build, with a header that turns its interface
into empty inline stubs when it is off, so callers need no `#ifdef`.
Alternatives are whole files with the same interface (memory management
with and without an MMU), not `#ifdef`s through a function.

**Rules:**

- `#ifdef` on a configuration belongs in headers and the Makefile, not
  in `.c` function bodies. Exceptions are rare and carry a comment
  saying why.
- Nothing outside `arch/<arch>/` includes another arch's files. The
  portable code includes `asm/<name>.h`, which each arch provides in
  `arch/<arch>/include/asm/` (found by `-I`), with the same interface.
- Hardware is reached through small helpers (port and MMIO access, PCI
  configuration space, DMA memory), never by an instruction written into
  a driver.
- Memory management, locking primitives (atomics, spinlocks) and the
  clock are per arch or per MMU unit; the portable code calls their
  interfaces.
- A microcontroller **never vetoes** a PC design. It only requires that the
  feature can be switched off. PC-only units are fine.
- The shared core is a short, explicit list: scheduler and processes,
  VFS, tty, pipes, the system call dispatch, a small filesystem, the ELF
  (or relocatable) loader.

**Profiles** name a set of units, so nobody tunes options one by one:

| Profile | Machine | Units, roughly |
|---|---|---|
| `pc` | x86-64 PC or VM (today's build) | everything: PCI, ACPI, the device gate, IOMMU, namespaces, seccomp, ext4, networking, the drivers |
| `sbc` | aarch64 / riscv64 boards, MIPS routers (later) | `pc` minus ACPI and PCI where absent, plus a device tree |
| `micro` | ESP32 and the like | the shared core, no-MMU memory management, a small filesystem, UART; no PCI, no namespaces, no device gate |

The regression builds `pc` and boots it, and builds `micro` for a 32-bit
target (Xtensa or RV32) even before anything boots there. That build is
what keeps the boundary honest.

### Risks, and what guards them

- **Memory management** differs completely with and without an MMU
  (`fork` with copy-on-write, `mmap`, protection). One shared layer would
  be bad for both; it is two units with a thin common interface.
- **32 versus 64 bits:** pointer size, `long`, the Linux structure
  layouts. Code that assumes 64 bits fails on the `micro` build.
- **Unaligned access:** x86 tolerates it, Xtensa traps, RISC-V is slow or
  traps. Packet and filesystem parsing are the usual places. Use explicit
  byte-wise or `memcpy` loads where alignment is not known.
- **Atomics:** some ESP32 parts have none (the C3 is RV32IMC). Locking
  goes through per-arch helpers, so splitting the big kernel lock does not
  hard-code x86 instructions.
- **Build and test time:** a second build in the regression; the build machine is
  throttled, so `micro` is compile-only until a board runs it.
- **pxx back ends:** kernel code finds Xtensa and RV32 bugs; they are fixed
  in pxx (lockstep), which slows Rainyday at times and improves pxx.

### Rule: file data is copied, never shared with pipes or sockets

Pipes and socket buffers hold bytes they copied themselves, never a
reference to a cached file page. `splice`, `tee`, `vmsplice`, `sendfile`
and `copy_file_range` go through a kernel buffer (`kernel/syscall.c`).
There is no kernel TLS and no crypto on sockets; TLS is done in userspace.
A zero-copy optimization must not undo this. In Linux this is the class
of Dirty Pipe and Dirty Wrap (CVE-2026-145930): a write through a shared
page lands in the cached copy of a file the writer could only read.
Pipe and socket buffers have no page references at all, so a debug
assertion would have nothing to check.

One exception, with a boundary: GPU drivers. A client's pages can be given to the
userland GPU driver as a userptr (`dribuf_userptr`, `kernel/dev/dribuf.c`),
and the device may write them whatever the driver's file allows. So a
userptr takes only pages the client may write, write-faulted: a private
page is the client's own copy, and a shared one is a file the client may
write anyway. A read-only file mapping or the zero page is EFAULT
(`dribuftest`). Dma-bufs are the server's memfds or gated device memory,
never a client's file cache. A file mmap cannot reach the GPU any other
way.

## Drivers

Existing drivers are reused rather than written again wherever that is
practical; Rainyday writes drivers itself only where they are small and have
a public specification (virtio, AHCI, NVMe, e1000), or are needed to boot.

**Sources** (licences per `PROVENANCE.md`):

- **NetBSD rump kernels:** unmodified NetBSD drivers on a thin host layer,
  in the kernel or as an ordinary process. The candidate for USB (xHCI,
  HID, mass storage), audio (HD Audio) and NICs. Its state must be checked
  first (ticket 0009 (`docs/tickets/done/`)).
- **FreeBSD drivers through a shim,** as Haiku does for network and Wi-Fi.
- **Linux drivers through a LinuxKPI-style layer** (as FreeBSD does for
  GPUs): large, GPL, realistically only for GPUs and later.

**In the kernel:** what is needed to boot (the disk and network drivers for
the root filesystem), the console (boot framebuffer, `/dev/fb0`),
interrupts, DMA, the IOMMU, and the device gate. GPU drivers, when they
come, are kernel code.

**In userland**, where possible (the whole idea: `docs/userland-drivers.md`): a driver is a process that gets its
device through the **device gate** (a VFIO-style interface: the device's
registers mapped, memory it may DMA into, its interrupts as an eventfd)
and hands its results back through Linux's existing interfaces: `uinput`
(keyboards, mice), `tun`/`tap` (network), NBD or FUSE (storage), CUSE or
an ALSA plugin (sound). A crashing driver is then a crashing process.

**Isolation of driver processes:** each driver runs as its own user (per
driver instance where practical, per class to start: `drv-usb`, `drv-snd`),
which may open only its own device and the interface it feeds, in its own
mount namespace, under a seccomp filter. Rainyday has the uids, the mount
namespaces and seccomp already. Some trust cannot be removed: a keyboard
driver can type anything, a disk driver sees the disk.

**The IOMMU is optional.** Without one, a device can be pointed at any
memory, so process walls do not contain its DMA. The gate works in three
ways, chosen at boot and logged:

| | Userland drivers | Safety |
|---|---|---|
| IOMMU present | any driver user | the device reaches only that process's DMA buffers |
| no IOMMU (default) | only driver users marked trusted | as an in-kernel driver, plus crash isolation |
| no IOMMU, strict | none that use DMA | no userland drivers in practice |

The IOMMU is one interface with a backend per arch (Intel VT-d first; AMD-Vi,
ARM SMMU and the RISC-V IOMMU later), or none.

## Acceptance

Real programs, not code review. Each feature comes with a test in `user/`
that is run on Linux first, then on both kernels (gcc and pxx builds).
The rungs that got Rainyday to the MVP are in the git history and
`docs/MVP.md`.

## Open questions

- ESP32 Wi-Fi needs Espressif's binary blob; Ethernet or no network may be
  the honest first answer there.
- The program format without an MMU: PIE or an FDPIC-like format (busybox
  has a no-MMU build mode).
- Whether GPL code may be combined into a private, never-distributed
  build (the owner's decision; `PROVENANCE.md` rules today).

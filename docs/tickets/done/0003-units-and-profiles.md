---
id: 0003
type: feature
area: build
prio: 50
parent:
blocked-by:
owner: 
created: 2026-11-14
summary: Optional subsystems are whole units chosen by a profile; #ifdef on configuration only in headers and the Makefile.
---

# 0003 Units and profiles in the build

State: done (the mechanism and seven units; more units as follow-ups below)

The Makefile chooses whole files per unit (`ARCH`, `PROFILE`, Linux's
`obj-$(CONFIG_X)` pattern); a generated or hand-kept `config.h` per
profile defines `CONFIG_*`; each unit's header gives inline stubs when
off. First units: PCI, ACPI, AHCI, NVMe, e1000, virtio, namespaces,
seccomp, ptrace, ext2/3/4, networking, the screen console.

Done when: `make PROFILE=pc` gives today's kernel; switching a unit off
builds and boots (minus that feature); no `#ifdef CONFIG_` in `.c` bodies
except with a comment.

## How it works

- `kernel/config/<profile>.mk` sets `ARCH` and `CONFIG_<UNIT> := y` for
  each unit that is on. `make PROFILE=<name>` (default `pc`) builds into
  `build/<toolchain>` for `pc`, `build/<toolchain>-<profile>` otherwise.
- The Makefile names a unit's files with `$(call unit,NAME,files)`, in
  the source list's own order (so the link order, and the `pc` kernel,
  stay as they were: byte-identical with gcc and with pxx).
- `$(BUILD)/include/config.h` is generated from the profile: one
  `#define CONFIG_<UNIT> 1` per unit that is on. Headers include it.
- A unit's header declares its functions when it is on and gives
  `static inline` stubs when it is off (PCI finds nothing, a disk driver
  finds no disks, seccomp answers `EINVAL` as Linux without it does).
- `make check-units` fails on a `#if` over a `CONFIG_` in any `.c` file
  (an exception carries `unit-ifdef-ok` and a reason).

## Units so far

| Unit | Files | Off means |
|---|---|---|
| `SCREEN` | `arch/x86_64/screen.c`, `kbd.c`, `dev/font.c` | serial console only |
| `PCI` | `dev/pci.c`, `arch/x86_64/pci.c` | no PCI devices (virtio over MMIO still works) |
| `VIRTIO` | `dev/virtio.c`, `dev/virtio_blk.c`, `net/virtio_net.c` | no virtio disks or network |
| `AHCI` | `dev/ahci.c` | no SATA disks |
| `NVME` | `dev/nvme.c` | no NVMe disks |
| `NBD` | `dev/nbd.c` | no /dev/nbdN (no USB storage) |
| `E1000` | `net/e1000.c` | no Intel network card |
| `SECCOMP` | `seccomp.c` | `seccomp(2)` and `PR_SET_SECCOMP` answer `EINVAL` |
| `AML` | `acpi/aml.c`, `acpi/acpi_ns.c`, `acpi/ec.c`, `arch/x86_64/acpi_aml.c`, `acpi_os.c` | PCI lines as the firmware wrote them, `\_S5` by pattern, no power button |

Profiles: `pc` (all of them) and `microvm` (virtio only: Firecracker and
QEMU's microvm).

## Follow-ups (units still to make)

Units for ptrace, namespaces, ACPI, ext2/3/4, networking as a whole,
the screen's arch split, and the `micro` profile itself (0004).

## Log

- 2026-11-18: moved into the ticket folders (status was the State line above).

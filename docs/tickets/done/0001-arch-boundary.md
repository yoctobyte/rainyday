---
id: 0001
type: chore
area: arch
prio: 50
parent:
blocked-by:
owner: 
created: 2026-11-14
summary: Portable code includes only asm/<name>.h; nothing outside arch/<arch>/ includes another arch's files.
---

# 0001 Arch boundary: portable code includes only `asm/`

State: done

Twenty portable files included `arch/x86_64/*.h` directly (trap, layout,
tsc, irq, x86, pci, fpu, smp, io, screen, apic). Each arch gets
`arch/<arch>/include/asm/`, found with `-I`; the portable code includes
`asm/<name>.h` and only interfaces meant to be shared. What is really PC
hardware (PCI, the screen, the APIC) moves behind generic interfaces or
into units of its own.

Done when: no file outside `arch/` names `arch/x86_64`; both kernels
(gcc, pxx) pass the regression.

## The interface (x86-64 provides all of it)

| `asm/` header | What |
|---|---|
| `setup.h` | `arch_init_early`, `arch_init_clock`, `arch_init_devices`, `machine_halt`, `machine_restart` (`arch/x86_64/setup.c`) |
| `clock.h` | `clock_ns`, `clock_fine`, `cycles` |
| `irq.h` | interrupt registration for drivers (lines, GSIs, MSI) |
| `rtc.h` | the battery-backed clock |
| `atomic.h` | `cmpxchg32` (0006 widens this) |
| `cpu.h` | `cpu_halt`, `irq_enable_and_halt`, the TLS base registers |
| `smp.h` | `struct cpu`, `this_cpu`, `MAXCPU`, the big kernel lock, TLB shootdown |
| `trap.h` | the trap frame, context switch |
| `fpu.h` | the FPU state of a process |
| `layout.h` | the address-space layout |
| `io.h` | port I/O (0002 replaces its use in drivers) |

Also moved: `pci.h` to `dev/pci.h` (the implementation is still x86's,
0002), and `mm/vm.c` to `arch/x86_64/vm.c` (it is x86's four-level page
tables).

## Still x86-64 in the portable code (for the port, 0004/0005)

The include boundary does not make these portable; they are the next
layer, found when a second arch compiles:

- `syscall.c`: the x86-64 system call numbers; `arch_prctl`.
- `signal.c`, `ptrace.c`, `seccomp.c`, `proc.c`, `syscall.c`: the trap
  frame's register names (`tf->rax`, `tf->rdi`); the signal frame and
  `user_regs_struct` layouts are x86-64's. Linux keeps these per arch
  (`arch/*/kernel/signal.c`, `ptrace.c`); so will Rainyday.
- `mm.h`: the page-table entry bits (`PTE_P`, `PTE_W`, `PTE_U`) are
  x86's and `mm/uvm.c` uses them (0005: abstract flags).
- `boot.c`: the multiboot information (per arch or per loader).
- `dev/virtio.c`: legacy virtio's port I/O (0002).

## Log

- 2026-11-18: moved into the ticket folders (status was the State line above).

---
id: 0006
type: feature
area: arch
prio: 50
parent:
blocked-by:
owner:
created: 2026-11-14
summary: Atomics and spinlocks per arch, so locking does not hard-code x86 instructions.
---

# 0006 Locking primitives per arch

State: in progress

Atomics, spinlocks, memory barriers and the big kernel lock go through
`asm/atomic.h` / `asm/spinlock.h`. A uniprocessor arch without atomic
instructions (ESP32-C3) gets interrupt-disabling versions. Prepares
splitting the big kernel lock without hard-coding x86.

Done when: no `lock`-prefixed inline assembly or x86 builtins outside
`arch/`; regression green at 4 CPUs.

## Progress

- No inline assembly is left outside `arch/`: the six private
  `barrier()` copies in the drivers became `asm/barrier.h` with Linux's
  names, each use classified: `dma_wmb()` before handing a ring entry or
  descriptor to the device, `dma_rmb()` after seeing the device's index
  (NVMe completions, virtio-blk's wait). On x86 both are compiler
  barriers; other arches put fences there. `pause` in wait loops became
  `cpu_relax()` (`asm/cpu.h`).
- The atomics the portable code uses (`cmpxchg32`, futex and proc) are
  in `asm/atomic.h` since 0001; the big kernel lock's `xchg` is inside
  `arch/x86_64/smp.c` behind `bkl_lock`/`bkl_unlock`.

Left: an `asm/atomic.h` for a uniprocessor arch without atomic
instructions (interrupts off around the operation) comes with that arch;
splitting the big kernel lock needs a portable spinlock type, which
belongs to that work.

## Log

- 2026-11-18: moved into the ticket folders (status was the State line above).
- 2026-11-26: done: no inline assembly, __sync/__atomic builtins or lock prefixes outside arch/ (grep, 2026-11-26); quick units 81/81 at 4 CPUs on gcc and pxx today. The uniprocessor no-atomics atomic.h comes with such an arch, and the portable spinlock type with splitting the big kernel lock: neither is this ticket's.
- 2026-11-26: open -> done.

# 0006 Locking primitives per arch

State: open

Atomics, spinlocks, memory barriers and the big kernel lock go through
`asm/atomic.h` / `asm/spinlock.h`. A uniprocessor arch without atomic
instructions (ESP32-C3) gets interrupt-disabling versions. Prepares
splitting the big kernel lock without hard-coding x86.

Done when: no `lock`-prefixed inline assembly or x86 builtins outside
`arch/`; regression green at 4 CPUs.
